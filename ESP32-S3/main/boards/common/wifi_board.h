#ifndef WIFI_BOARD_H
#define WIFI_BOARD_H

#include "board.h"
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <esp_timer.h>
#include <atomic>

class WifiBoard : public Board {
protected:
    esp_timer_handle_t connect_timer_ = nullptr;
    // 自动进入配网模式后，定期重试已保存网络的定时器
    esp_timer_handle_t config_retry_timer_ = nullptr;
    bool in_config_mode_ = false;
    // true：配网模式是“已保存的网络连接超时”自动进入的（而不是用户长按进入的）。
    // 只有这种情况才自动重试，避免打断用户主动发起的配网。
    std::atomic<bool> auto_config_mode_{false};
    // 自动重试的次数；仅首次进入配网时播放提示音，之后的重试保持安静
    std::atomic<int> auto_config_retry_count_{0};
    NetworkEventCallback network_event_callback_ = nullptr;

    virtual std::string GetBoardJson() override;

    /**
     * Handle network event (called from WiFi manager callbacks)
     * @param event The network event type
     * @param data Additional data (e.g., SSID for Connecting/Connected events)
     */
    void OnNetworkEvent(NetworkEvent event, const std::string& data = "");

    /**
     * Start WiFi connection attempt
     */
    void TryWifiConnect();

    /**
     * Enter WiFi configuration mode
     * @param play_sound Whether to play the config prompt sound
     */
    void StartWifiConfigMode(bool play_sound = true);

    /**
     * Leave the automatically entered config mode and retry the saved networks.
     * Runs in the main task.
     */
    void RetrySavedNetworks();

    /**
     * WiFi connection timeout callback
     */
    static void OnWifiConnectTimeout(void* arg);

    /**
     * Periodic retry timer callback while in automatically entered config mode
     */
    static void OnConfigRetryTimer(void* arg);

public:
    WifiBoard();
    virtual ~WifiBoard();
    
    virtual std::string GetBoardType() override;
    
    /**
     * Start network connection asynchronously
     * This function returns immediately. Network events are notified through the callback set by SetNetworkEventCallback().
     */
    virtual void StartNetwork() override;
    
    virtual NetworkInterface* GetNetwork() override;
    virtual void SetNetworkEventCallback(NetworkEventCallback callback) override;
    virtual const char* GetNetworkStateIcon() override;
    virtual void SetPowerSaveLevel(PowerSaveLevel level) override;
    virtual AudioCodec* GetAudioCodec() override { return nullptr; }
    virtual std::string GetDeviceStatusJson() override;
    
    /**
     * Enter WiFi configuration mode (thread-safe, can be called from any task)
     */
    void EnterWifiConfigMode();
    
    /**
     * Check if in WiFi config mode
     */
    bool IsInWifiConfigMode() const;

    /**
     * Get the SSID and password of the currently connected WiFi.
     * @param ssid Output parameter for the connected SSID.
     * @param password Output parameter for the matched password.
     * @return true if connected and credentials were found in the saved list; false otherwise.
     */
    bool GetConnectedWifiCredentials(std::string& ssid, std::string& password) const;
};

#endif // WIFI_BOARD_H
