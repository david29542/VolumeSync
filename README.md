# VolumeSync
# VolumeSync 🎧🔊

A lightweight, zero-latency utility for Windows that synchronizes volume level adjustments in real-time across multiple physical audio endpoints/sound cards.

---

## 💡 Why VolumeSync?

On Windows, when you have multiple audio devices (e.g., headphones, desktop speakers, and a USB DAC) connected simultaneously, adjusting the system tray volume slider only controls the *active default device*. 

Traditional workarounds (like Voicemeeter) rely on virtual audio drivers that intercept and decode your audio streams. This often leads to configuration headaches, audio crackling, high CPU usage, and noticeable audio latency in competitive gaming.

**VolumeSync** takes a completely different, elegant approach: **It only synchronizes the volume control commands at the OS level.** It does not touch, intercept, or process your actual audio stream.

---

## ✨ Features

- 🚀 **Extreme Performance:** Memory usage is `< 5MB`, with `~0%` CPU utilization.
- ⚡ **Zero Latency & Zero Distortion:** No virtual drivers or software mixing involved. Your hardware retains 100% native, lossless audio quality.
- 📦 **Portable & Standalone:** Statically compiled to a single `~1.5MB` executable with no installation required.
- 🔌 **Auto-Discovery:** Automatically detects the current Windows default playback device (Host) and synchronizes all other enabled physical devices (Targets). No configuration files needed.
- 🥷 **Completely Invisible:** Runs silently in the background with no annoying terminal or console windows.

---

## 🛠️ How to Compile (Build)

This project is written in C++ utilizing Windows Core Audio APIs (WASAPI). It is highly recommended to use **MinGW (GCC)** for static compilation to ensure the executable runs standalone on any Windows PC.

```bash
# Compile command (The -mwindows flag ensures the console window is completely hidden at startup)
g++ -O3 VolumeSync.cpp -o VolumeSync.exe -lole32 -luuid -static -mwindows
