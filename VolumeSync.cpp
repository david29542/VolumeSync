#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <iostream>
#include <vector>

// 宣告全域變數，用來存放需要被同步的目標聲卡音量控制介面
std::vector<IAudioEndpointVolume*> g_TargetVolumes;
IAudioEndpointVolume* g_DefaultVolume = nullptr;
IMMDeviceEnumerator* g_Enumerator = nullptr;

// 自定義的監聽器類別，繼承自 Windows 原生音量回呼介面
class CVolumeCallback : public IAudioEndpointVolumeCallback {
public:
    ULONG m_refCount = 1;

    STDMETHODIMP QueryInterface(REFIID riid, void** ppvInterface) {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioEndpointVolumeCallback)) {
            *ppvInterface = static_cast<IAudioEndpointVolumeCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppvInterface = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() {
        ULONG ulRef = InterlockedDecrement(&m_refCount);
        if (ulRef == 0) delete this;
        return ulRef;
    }

    // 【核心聯動】當任務欄預設喇叭音量改變時，Windows 會自動觸發這個函式
    STDMETHODIMP OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA pNotify) {
        if (pNotify == NULL) return E_POINTER;
        
        // 抓取當前預設裝置的新音量 (0.0 到 1.0 之間)
        float newVolume = pNotify->fMasterVolume;
        BOOL muted = pNotify->bMuted;

        // 將此音量實時寫入其他所有啟用的聲卡
        for (auto* pVolume : g_TargetVolumes) {
            pVolume->SetMasterVolumeLevelScalar(newVolume, NULL);
            pVolume->SetMute(muted, NULL);
        }
        return S_OK;
    }
};

CVolumeCallback* g_Callback = new CVolumeCallback();

// 重新整理並綁定所有音訊設備
void RefreshAudioDevices() {
    // 清空舊的設備指針
    for (auto* pVolume : g_TargetVolumes) if (pVolume) pVolume->Release();
    g_TargetVolumes.clear();
    if (g_DefaultVolume) {
        g_DefaultVolume->UnregisterControlChangeNotify(g_Callback);
        g_DefaultVolume->Release();
        g_DefaultVolume = nullptr;
    }

    // 1. 獲取當前預設的播放裝置
    IMMDevice* pDefaultDevice = nullptr;
    if (SUCCEEDED(g_Enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &pDefaultDevice))) {
        pDefaultDevice->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, NULL, (void**)&g_DefaultVolume);
        
        // 讓監聽器註冊到預設裝置上
        if (g_DefaultVolume) {
            g_DefaultVolume->RegisterControlChangeNotify(g_Callback);
        }
        
        // 獲取預設裝置的 ID，用來在後面過濾掉自己
        LPWSTR defaultDeviceId = NULL;
        pDefaultDevice->GetId(&defaultDeviceId);

        // 2. 列舉系統中所有啟用的播放裝置
        IMMDeviceCollection* pCollection = nullptr;
        if (SUCCEEDED(g_Enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &pCollection))) {
            UINT count = 0;
            pCollection->GetCount(&count);
            for (UINT i = 0; i < count; i++) {
                IMMDevice* pDevice = nullptr;
                if (SUCCEEDED(pCollection->Item(i, &pDevice))) {
                    LPWSTR deviceId = NULL;
                    pDevice->GetId(&deviceId);
                    
                    // 如果這個裝置不是預設裝置，就把牠加入同步名單
                    if (wcscmp(defaultDeviceId, deviceId) != 0) {
                        IAudioEndpointVolume* pVolume = nullptr;
                        if (SUCCEEDED(pDevice->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, NULL, (void**)&pVolume))) {
                            g_TargetVolumes.push_back(pVolume);
                            
                            // 初始化音量：讓牠立刻跟預設裝置同步
                            float currentVol = 0.0f;
                            BOOL currentMute = FALSE;
                            g_DefaultVolume->GetMasterVolumeLevelScalar(&currentVol);
                            g_DefaultVolume->GetMute(&currentMute);
                            pVolume->SetMasterVolumeLevelScalar(currentVol, NULL);
                            pVolume->SetMute(currentMute, NULL);
                        }
                    }
                    CoTaskMemFree(deviceId);
                    pDevice->Release();
                }
            }
            pCollection->Release();
        }
        CoTaskMemFree(defaultDeviceId);
        pDefaultDevice->Release();
    }
}

// 隱藏主視窗的 WinMain 入口，確保程式在背景完全無形運作
int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
    // 初始化 COM 庫
    CoInitializeEx(NULL, COINIT_MULTITHREADED);

    // 建立設備列舉器
    CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&g_Enumerator);
    
    if (!g_Enumerator) return 1;

    // 第一次初始化音訊設備綁定
    RefreshAudioDevices();

    // 建立一個簡單的消息循環，讓程式保持在背景運行
    MSG msg;
    // 這裡我們每 5 秒可以在背景被動檢查一下有沒有拔插耳機（選做，此處用基本循環保持存活）
    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    // 釋放資源
    if (g_DefaultVolume) g_DefaultVolume->UnregisterControlChangeNotify(g_Callback);
    for (auto* pVolume : g_TargetVolumes) if (pVolume) pVolume->Release();
    if (g_DefaultVolume) g_DefaultVolume->Release();
    if (g_Enumerator) g_Enumerator->Release();
    g_Callback->Release();
    CoUninitialize();
    return 0;
}