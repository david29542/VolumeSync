#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <vector>

#define WM_REFRESH_AUDIO_DEVICES (WM_USER + 101)
#define REFRESH_MAX_RETRY        3
#define REFRESH_RETRY_DELAY_MS   400

// ====================== 前置宣告 ======================
class AudioDeviceManager;

// ====================== Callback ======================
class CVolumeCallback : public IAudioEndpointVolumeCallback {
    LONG m_refCount = 1;
    AudioDeviceManager* m_Manager;
public:
    CVolumeCallback(AudioDeviceManager* mgr) : m_Manager(mgr) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv);
    STDMETHODIMP_(ULONG) AddRef()  { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() { ULONG r = InterlockedDecrement(&m_refCount); if (!r) delete this; return r; }
    STDMETHODIMP OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA pNotify);
};

class CDeviceNotification : public IMMNotificationClient {
    LONG m_refCount = 1;
    AudioDeviceManager* m_Manager;
public:
    CDeviceNotification(AudioDeviceManager* mgr) : m_Manager(mgr) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv);
    STDMETHODIMP_(ULONG) AddRef()  { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() { ULONG r = InterlockedDecrement(&m_refCount); if (!r) delete this; return r; }

    STDMETHODIMP OnDefaultDeviceChanged(EDataFlow f, ERole r, LPCWSTR);
    STDMETHODIMP OnDeviceAdded(LPCWSTR);
    STDMETHODIMP OnDeviceRemoved(LPCWSTR);
    STDMETHODIMP OnDeviceStateChanged(LPCWSTR, DWORD);
    STDMETHODIMP OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) { return S_OK; }
};

// ====================== AudioDeviceManager ======================
class AudioDeviceManager {
public:
    std::vector<IAudioEndpointVolume*> m_TargetVolumes;
    IAudioEndpointVolume*  m_DefaultVolume  = nullptr;
    IMMDeviceEnumerator*   m_Enumerator     = nullptr;
    CVolumeCallback*       m_VolumeCallback = nullptr;
    CDeviceNotification*   m_DeviceNotify   = nullptr;
    SRWLOCK                m_SRWLock        = SRWLOCK_INIT;
    GUID                   m_SyncContextGUID{};
    DWORD                  m_MainThreadId   = 0;
    bool                   m_CoInitialized  = false;
    int                    m_RetryLeft      = 0;
    UINT_PTR               m_TimerId        = 0;

    AudioDeviceManager();
    ~AudioDeviceManager();

    void RequestRefresh();
    void DoRefresh();
    void HandleTimerNotify(UINT_PTR idEvent);
    void SafeSyncVolume(float vol, BOOL mute);
    bool Refresh();

private:
    void KillRetryTimer();
};

// ====================== AudioDeviceManager 實作 ======================

AudioDeviceManager::AudioDeviceManager() : m_MainThreadId(GetCurrentThreadId()) {
    CoCreateGuid(&m_SyncContextGUID);

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    m_CoInitialized = SUCCEEDED(hr);

    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator), (void**)&m_Enumerator))) {
        m_VolumeCallback = new CVolumeCallback(this);
        m_DeviceNotify   = new CDeviceNotification(this);
        m_Enumerator->RegisterEndpointNotificationCallback(m_DeviceNotify);

        // 修正：賦予啟動時與平常相同的重試權利，開機自啟時音訊服務未就緒也能重試
        m_RetryLeft = REFRESH_MAX_RETRY;
        DoRefresh();
    }
}

AudioDeviceManager::~AudioDeviceManager() {
    KillRetryTimer();

    if (m_Enumerator)
        m_Enumerator->UnregisterEndpointNotificationCallback(m_DeviceNotify);

    IAudioEndpointVolume* oldDefault = nullptr;
    std::vector<IAudioEndpointVolume*> oldTargets;
    {
        AcquireSRWLockExclusive(&m_SRWLock);
        oldDefault = m_DefaultVolume;
        m_DefaultVolume = nullptr;
        oldTargets.swap(m_TargetVolumes);
        ReleaseSRWLockExclusive(&m_SRWLock);
    }

    if (oldDefault) {
        oldDefault->UnregisterControlChangeNotify(m_VolumeCallback);
        oldDefault->Release();
    }
    for (auto* p : oldTargets) if (p) p->Release();

    if (m_Enumerator)     m_Enumerator->Release();
    if (m_VolumeCallback) m_VolumeCallback->Release();
    if (m_DeviceNotify)   m_DeviceNotify->Release();

    if (m_CoInitialized) CoUninitialize();
}

void AudioDeviceManager::KillRetryTimer() {
    if (m_TimerId != 0) {
        KillTimer(nullptr, m_TimerId);
        m_TimerId = 0;
    }
}

void AudioDeviceManager::RequestRefresh() {
    m_RetryLeft = REFRESH_MAX_RETRY;
    KillRetryTimer();
    PostThreadMessage(m_MainThreadId, WM_REFRESH_AUDIO_DEVICES, 0, 0);
}

void AudioDeviceManager::DoRefresh() {
    if (!Refresh() && m_RetryLeft > 0) {
        m_RetryLeft--;
        m_TimerId = SetTimer(nullptr, 0, REFRESH_RETRY_DELAY_MS, nullptr);
    } else {
        KillRetryTimer();
        m_RetryLeft = 0;
    }
}

void AudioDeviceManager::HandleTimerNotify(UINT_PTR idEvent) {
    if (m_TimerId != 0 && idEvent == m_TimerId) {
        KillRetryTimer();
        DoRefresh();
    }
}

void AudioDeviceManager::SafeSyncVolume(float vol, BOOL mute) {
    std::vector<IAudioEndpointVolume*> snapshot;
    {
        AcquireSRWLockShared(&m_SRWLock);
        for (auto* p : m_TargetVolumes)
            if (p) { p->AddRef(); snapshot.push_back(p); }
        ReleaseSRWLockShared(&m_SRWLock);
    }

    for (auto* p : snapshot) {
        p->SetMasterVolumeLevelScalar(vol, &m_SyncContextGUID);
        p->SetMute(mute, &m_SyncContextGUID);
        p->Release();
    }
}

bool AudioDeviceManager::Refresh() {
    if (!m_Enumerator) return false;

    IMMDevice*            pDefDev  = nullptr;
    IAudioEndpointVolume* newDef   = nullptr;
    IMMDeviceCollection*  pColl    = nullptr;
    std::vector<IAudioEndpointVolume*> newTargets;

    if (FAILED(m_Enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &pDefDev)))
        return false;

    if (FAILED(pDefDev->Activate(__uuidof(IAudioEndpointVolume),
                                  CLSCTX_ALL, nullptr, (void**)&newDef)) || !newDef) {
        pDefDev->Release();
        return false;
    }

    float curVol  = 0.5f;
    BOOL  curMute = FALSE;
    newDef->GetMasterVolumeLevelScalar(&curVol);
    newDef->GetMute(&curMute);

    if (SUCCEEDED(m_Enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &pColl)) && pColl) {
        LPWSTR defId = nullptr;
        pDefDev->GetId(&defId);

        UINT count = 0;
        pColl->GetCount(&count);

        for (UINT i = 0; i < count; i++) {
            IMMDevice* pD = nullptr;
            if (FAILED(pColl->Item(i, &pD)) || !pD) continue;

            LPWSTR id = nullptr;
            if (SUCCEEDED(pD->GetId(&id))) {
                if (defId && wcscmp(defId, id) != 0) {
                    IAudioEndpointVolume* pV = nullptr;
                    if (SUCCEEDED(pD->Activate(__uuidof(IAudioEndpointVolume),
                                               CLSCTX_ALL, nullptr, (void**)&pV)) && pV) {
                        pV->SetMasterVolumeLevelScalar(curVol, &m_SyncContextGUID);
                        pV->SetMute(curMute, &m_SyncContextGUID);
                        newTargets.push_back(pV);
                    }
                }
                CoTaskMemFree(id);
            }
            pD->Release();
        }

        CoTaskMemFree(defId);
        pColl->Release();
    }
    pDefDev->Release();

    if (FAILED(newDef->RegisterControlChangeNotify(m_VolumeCallback))) {
        newDef->Release();
        for (auto* p : newTargets) if (p) p->Release();
        return false;
    }

    IAudioEndpointVolume* oldDefault = nullptr;
    std::vector<IAudioEndpointVolume*> oldTargets;
    {
        AcquireSRWLockExclusive(&m_SRWLock);
        oldDefault = m_DefaultVolume;
        oldTargets.swap(m_TargetVolumes);
        m_TargetVolumes = std::move(newTargets);
        m_DefaultVolume = newDef;
        ReleaseSRWLockExclusive(&m_SRWLock);
    }

    if (oldDefault) {
        oldDefault->UnregisterControlChangeNotify(m_VolumeCallback);
        oldDefault->Release();
    }
    for (auto* p : oldTargets) if (p) p->Release();

    return true;
}

// ====================== Callback 實作 ======================

STDMETHODIMP CVolumeCallback::QueryInterface(REFIID riid, void** ppv) {
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioEndpointVolumeCallback)) {
        *ppv = this; AddRef(); return S_OK;
    }
    *ppv = nullptr; return E_NOINTERFACE;
}

STDMETHODIMP CVolumeCallback::OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA pNotify) {
    if (pNotify && !IsEqualGUID(pNotify->guidEventContext, m_Manager->m_SyncContextGUID))
        m_Manager->SafeSyncVolume(pNotify->fMasterVolume, pNotify->bMuted);
    return S_OK;
}

STDMETHODIMP CDeviceNotification::QueryInterface(REFIID riid, void** ppv) {
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
        *ppv = this; AddRef(); return S_OK;
    }
    *ppv = nullptr; return E_NOINTERFACE;
}

STDMETHODIMP CDeviceNotification::OnDefaultDeviceChanged(EDataFlow f, ERole r, LPCWSTR) {
    if (f == eRender) m_Manager->RequestRefresh();
    return S_OK;
}
STDMETHODIMP CDeviceNotification::OnDeviceAdded(LPCWSTR)               { m_Manager->RequestRefresh(); return S_OK; }
STDMETHODIMP CDeviceNotification::OnDeviceRemoved(LPCWSTR)             { m_Manager->RequestRefresh(); return S_OK; }
STDMETHODIMP CDeviceNotification::OnDeviceStateChanged(LPCWSTR, DWORD) { m_Manager->RequestRefresh(); return S_OK; }

// ====================== WinMain ======================

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    // 單例保護
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Global\\VolumeSync_Final");
    if (!hMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    // 修正：在建立 Manager 之前強制建立訊息佇列，
    // 確保建構子內的 COM 回呼執行緒呼叫 PostThreadMessage 時佇列已存在
    MSG dummyMsg;
    PeekMessage(&dummyMsg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

    {
        AudioDeviceManager mgr;

        MSG msg;
        while (GetMessage(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_REFRESH_AUDIO_DEVICES) {
                MSG drain;
                while (PeekMessage(&drain, nullptr,
                                   WM_REFRESH_AUDIO_DEVICES,
                                   WM_REFRESH_AUDIO_DEVICES, PM_REMOVE)) {}
                mgr.DoRefresh();

            } else if (msg.message == WM_TIMER) {
                mgr.HandleTimerNotify(msg.wParam);

            } else {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
            }
        }
    }

    ReleaseMutex(hMutex);
    CloseHandle(hMutex);
    return 0;
}
