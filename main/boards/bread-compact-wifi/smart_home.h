#pragma once

// Andy Smart Home: low-voltage demonstration only. Hardware relay polarity
// MUST be confirmed by the owner; GPIOs remain inputs until web arming.
#include "mcp_server.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <mutex>
#include <string>
#include <string_view>
#include <driver/gpio.h>
#include <driver/ledc.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_err.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <esp_mac.h>
#include <nvs.h>
#include <mdns.h>
#include <functional>
#include <ctime>
#include <utility>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

class SmartHomeController {
    static constexpr const char* TAG = "AndyHome";
    static constexpr std::array<gpio_num_t, 3> pins_{GPIO_NUM_8, GPIO_NUM_9, GPIO_NUM_10};
    static constexpr std::array<const char*, 3> names_{"fan1", "fan2", "pump"};
    static constexpr int64_t pump_limit_us_ = 30LL * 1000 * 1000;

    // Unused by this board's display, audio and other smart-home GPIOs.
    static constexpr gpio_num_t door_pin_ = GPIO_NUM_12;
    static constexpr ledc_mode_t door_mode_ = LEDC_LOW_SPEED_MODE;
    static constexpr ledc_channel_t door_channel_ = LEDC_CHANNEL_7;
    static constexpr ledc_timer_t door_timer_ = LEDC_TIMER_3;
    static constexpr int64_t door_limit_us_ = 1200000;
    static constexpr uint32_t door_closed_us_ = 1000;
    static constexpr uint32_t door_open_us_ = 1500;
    bool door_pin_ok_ = false, door_pwm_ready_ = false, door_fault_ = false, door_armed_ = false;
    int door_target_ = -1;
    int64_t door_deadline_ = 0;

    // Active-high external buzzer driver, with hardware pulldown. This is a
    // supervised educational model, NOT a fire/gas detection or suppression system.
    static constexpr gpio_num_t buzzer_pin_ = GPIO_NUM_11;
    static constexpr int64_t demo_pump_us_ = 5LL * 1000 * 1000;
    static constexpr int gas_hysteresis_ = 100;
    static constexpr int64_t demo_session_us_ = 10LL * 60 * 1000 * 1000;
    static constexpr int64_t demo_cooldown_us_ = 20LL * 1000 * 1000;
    static constexpr unsigned demo_session_limit_ = 3;
    int64_t demo_session_deadline_ = 0, demo_next_start_ = 0;
    unsigned demo_remaining_ = 0;
    bool buzzer_pin_ok_ = false, buzzer_fault_ = false, buzzer_on_ = false;
    bool alarm_armed_ = false, gas_alarm_ = false, gas_fault_ = false, flame_alarm_ = false;
    int gas_threshold_ = -1, flame_active_ = -1;
    unsigned gas_count_ = 0, flame_count_ = 0, gas_valid_count_ = 0;
    int64_t buzzer_test_deadline_ = 0;
    bool pump_demo_armed_ = false, auto_pump_running_ = false;

    std::mutex mutex_;
    std::array<bool, 3> on_{};
    bool armed_ = false;
    bool network_available_ = false;
    bool active_low_ = true;
    bool relay_pins_ok_ = false;
    bool flame_ok_ = false;
    adc_oneshot_unit_handle_t adc_ = nullptr;
    esp_timer_handle_t pump_timer_ = nullptr;
    bool timer_ok_ = false;
    int64_t pump_deadline_ = 0;
    httpd_handle_t server_ = nullptr;
    std::string web_key_;
    std::string device_id_;
    std::mutex key_mutex_;
    bool mdns_started_ = false;
    bool wifi_setup_pending_ = false;
    std::function<void()> wifi_setup_callback_;
    // Persist only verified configuration, never output states or pump demo permission.
    int saved_relay_ = -1, saved_flame_ = -1, saved_gas_ = -1;
    bool saved_door_ = false, saved_alarm_ = false, profile_ok_ = true, profile_loaded_ = false;
    struct AlertEvent { const char* kind = ""; int value = -1; int64_t uptime = 0; int64_t epoch = 0; };
    std::array<AlertEvent, 32> history_{};
    size_t log_head_ = 0, log_count_ = 0;
    uint32_t history_rev_ = 0;

    struct ActivityEvent {
        std::string label, source, detail, batch;
        bool ok=false; int64_t uptime=0, epoch=0;
    };
    std::array<ActivityEvent,32> activity_{};
    size_t activity_head_=0, activity_count_=0;

    static std::string JsonString(std::string_view value) {
        std::string out="\"";
        for(unsigned char c:value){
            if(c=='"' || c=='\\') out+='\\';
            out+=c<32?' ':static_cast<char>(c);
        }
        return out+"\"";
    }
    void RecordActivityLocked(const char* label,const char* source,bool ok,std::string detail={},const char* batch=""){
        const auto wall=static_cast<int64_t>(std::time(nullptr));
        activity_[activity_head_]={label,source,std::move(detail),batch,ok,esp_timer_get_time()/1000000,wall>1700000000?wall:0};
        activity_head_=(activity_head_+1)%activity_.size();
        if(activity_count_<activity_.size())++activity_count_;
        ++history_rev_;
    }
    void RecordActivity(const char* label,const char* source,bool ok,std::string detail={},const char* batch=""){
        std::lock_guard<std::mutex> lock(mutex_);
        RecordActivityLocked(label,source,ok,std::move(detail),batch);
    }
    void ClearActivity(){
        std::lock_guard<std::mutex> lock(mutex_);
        for(auto& e:activity_) e=ActivityEvent{};
        activity_head_=activity_count_=0; ++history_rev_;
    }
    static const char* DeviceLabel(std::string_view name,bool on){
        if(name=="fan1")return on?"Bật quạt 1":"Tắt quạt 1";
        if(name=="fan2")return on?"Bật quạt 2":"Tắt quạt 2";
        if(name=="pump")return on?"Bật máy bơm":"Tắt máy bơm";
        return "Thiết bị không hợp lệ";
    }

    void RecordLocked(const char* kind, int value) {
        const auto wall = static_cast<int64_t>(std::time(nullptr));
        history_[log_head_] = {kind, value, esp_timer_get_time()/1000000, wall > 1700000000 ? wall : 0};
        log_head_ = (log_head_ + 1) % history_.size();
        if (log_count_ < history_.size()) ++log_count_;
        ++history_rev_;
    }

    std::string History() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string result = "{\"events\":[";
        for (size_t i=0; i<log_count_; ++i) {
            const auto& e = history_[(log_head_ + history_.size() - 1 - i) % history_.size()];
            char item[180];
            snprintf(item,sizeof(item),"%s{\"kind\":\"%s\",\"value\":%d,\"uptime\":%lld,\"epoch\":%lld}",
                i ? "," : "", e.kind,e.value,(long long)e.uptime,(long long)e.epoch);
            result += item;
        }
        result += "],\"activity\":[";
        for(size_t i=0;i<activity_count_;++i){
            const auto& a=activity_[(activity_head_+activity_.size()-1-i)%activity_.size()];
            if(i)result+=',';
            result += "{\"label\":"+JsonString(a.label)+",\"source\":"+JsonString(a.source)+
                ",\"detail\":"+JsonString(a.detail)+",\"batch\":"+JsonString(a.batch)+
                ",\"ok\":"+(a.ok?std::string("true"):std::string("false"))+
                ",\"uptime\":"+std::to_string(a.uptime)+",\"epoch\":"+std::to_string(a.epoch)+"}";
        }
        return result + "]}";
    }
    void ClearHistory() {
        std::lock_guard<std::mutex> lock(mutex_);
        log_head_=log_count_=0; ++history_rev_;
    }

    bool SaveProfileLocked() {
        nvs_handle_t nvs{};
        if (nvs_open("andy_home", NVS_READWRITE, &nvs) != ESP_OK) { profile_ok_=false; return false; }
        char data[64];
        snprintf(data,sizeof(data),"3,%d,%d,%d,%d,%d", saved_relay_,saved_door_?1:0,saved_alarm_?1:0,saved_flame_,saved_gas_);
        profile_ok_ = nvs_set_str(nvs,"profile_v3",data)==ESP_OK && nvs_commit(nvs)==ESP_OK;
        nvs_close(nvs);
        return profile_ok_;
    }
    void LoadProfileLocked() {
        if (profile_loaded_) return;
        profile_loaded_=true;
        nvs_handle_t nvs{};
        if(nvs_open("andy_home",NVS_READWRITE,&nvs)!=ESP_OK){profile_ok_=false;return;}
        char data[64]{};size_t sz=sizeof(data);
        if(nvs_get_str(nvs,"profile_v3",data,&sz)==ESP_OK) {
            int relay,door,alarm,flame,gas;char extra;
            if(sscanf(data,"3,%d,%d,%d,%d,%d%c",&relay,&door,&alarm,&flame,&gas,&extra)==5 &&
                relay>=-1 && relay<=1 && door>=0 && door<=1 && alarm>=0 && alarm<=1 &&
                flame>=-1 && flame<=1 && (gas==-1 || (gas>gas_hysteresis_ && gas<4095))) {
                saved_relay_=relay;saved_door_=door==1;saved_alarm_=alarm==1;saved_flame_=flame;saved_gas_=gas;
            } else profile_ok_=false;
        }
        nvs_close(nvs);
    }
    void RestoreProfile() {
        int relay;bool door;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            LoadProfileLocked();
            if(!network_available_ || !timer_ok_ || !profile_ok_) return;
            relay=armed_?-1:saved_relay_;door=saved_door_&&!door_armed_;
            // Restore previously verified sensor thresholds; never arm the pump demo.
            if(saved_alarm_&&!alarm_armed_&&buzzer_pin_ok_&&!buzzer_fault_&&
                (saved_flame_<0||flame_ok_)&&(saved_gas_<0||adc_)) {
                if(WriteBuzzerLocked(false)){
                    flame_active_=saved_flame_;gas_threshold_=saved_gas_;alarm_armed_=true;
                    gas_alarm_=gas_fault_=flame_alarm_=false;
                    gas_count_=flame_count_=gas_valid_count_=0;
                    pump_demo_armed_=false;
                }
            }
        }
        if(relay>=0) Arm(relay==0,false);
        if(door) ArmDoor(false);
    }

    static std::string GenerateKey() {
        unsigned char random[16];
        char hex[33]{};
        esp_fill_random(random, sizeof(random));
        for (size_t i = 0; i < sizeof(random); ++i)
            snprintf(hex + i * 2, 3, "%02x", static_cast<unsigned>(random[i]));
        return hex;
    }

    static bool ValidKey(const std::string& s) {
        if (s.size() != 32) return false;
        for (char ch : s) if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
        return true;
    }

    bool LoadPairKey() {
        std::lock_guard<std::mutex> lock(key_mutex_);
        if (ValidKey(web_key_)) return true;
        nvs_handle_t nvs{};
        if (nvs_open("andy_home", NVS_READWRITE, &nvs) != ESP_OK) return false;
        char key[33]{};
        size_t size = sizeof(key);
        if (nvs_get_str(nvs, "pair_key", key, &size) == ESP_OK && size == sizeof(key) &&
            ValidKey(key)) {
            web_key_ = key;
            nvs_close(nvs);
            return true;
        }
        std::string fresh = GenerateKey();
        bool ok = nvs_set_str(nvs, "pair_key", fresh.c_str()) == ESP_OK && nvs_commit(nvs) == ESP_OK;
        nvs_close(nvs);
        if (ok) web_key_ = fresh;
        return ok;
    }

    bool RotatePairKey() {
        std::lock_guard<std::mutex> lock(key_mutex_);
        nvs_handle_t nvs{};
        if (nvs_open("andy_home", NVS_READWRITE, &nvs) != ESP_OK) return false;
        std::string fresh = GenerateKey();
        bool ok = nvs_set_str(nvs, "pair_key", fresh.c_str()) == ESP_OK && nvs_commit(nvs) == ESP_OK;
        nvs_close(nvs);
        if (ok) {
            web_key_ = fresh;
            ESP_LOGI(TAG, "New local pairing key (private): %s", web_key_.c_str());
        }
        return ok;
    }

    bool InitIdentity() {
        if (!device_id_.empty()) return true;
        uint8_t mac[6]{};
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) return false;
        char name[32]{};
        snprintf(name, sizeof(name), "andy-%02x%02x%02x", mac[3], mac[4], mac[5]);
        device_id_ = name;
        return true;
    }

    void StartDiscovery() {
        if (mdns_started_) return;
        if (mdns_init() != ESP_OK) {
            ESP_LOGW(TAG, "mDNS unavailable; use IP");
            return;
        }
        if (mdns_hostname_set(device_id_.c_str()) != ESP_OK ||
            mdns_instance_name_set(device_id_.c_str()) != ESP_OK ||
            mdns_service_add(device_id_.c_str(), "_andyhome", "_tcp", 8080, nullptr, 0) != ESP_OK) {
            mdns_free();
            ESP_LOGW(TAG, "mDNS registration failed; use IP");
            return;
        }
        mdns_started_ = true;
        ESP_LOGI(TAG, "Web hostname: http://%s.local:8080", device_id_.c_str());
    }

    static const char* Bool(bool b) { return b ? "true" : "false"; }

    static int Index(std::string_view name) {
        for (size_t i = 0; i < names_.size(); ++i) {
            if (name == names_[i]) return static_cast<int>(i);
        }
        return -1;
    }

    int Level(bool on) const {
        return (on != active_low_) ? 1 : 0;
    }

    bool DriveLocked(int i, bool on) {
        if (gpio_set_level(pins_[i], Level(on)) != ESP_OK) return false;
        if (i == 2) {
            if (on && !on_[i]) pump_deadline_ = esp_timer_get_time() + pump_limit_us_;
            if (!on) { pump_deadline_ = 0; auto_pump_running_ = false; }
        }
        on_[i] = on;
        return true;
    }

    bool AllOffLocked() {
        pump_demo_armed_ = false;
        if (!armed_) return false;
        bool ok = true;
        for (int i = 0; i < 3; ++i) {
            if (!DriveLocked(i, false)) ok = false;
        }
        return ok;
    }

    // This channel is owned exclusively by SmartHomeController. The mutex
    // serializes all writes from MCP, HTTP and esp_timer, so no fade service is needed.
    esp_err_t WriteDoorDutyLocked(uint32_t duty) {
        esp_err_t err = ledc_set_duty(door_mode_, door_channel_, duty);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Door ledc_set_duty(%lu): %s", static_cast<unsigned long>(duty), esp_err_to_name(err));
            return err;
        }
        err = ledc_update_duty(door_mode_, door_channel_);
        if (err != ESP_OK)
            ESP_LOGE(TAG, "Door ledc_update_duty: %s", esp_err_to_name(err));
        return err;
    }

    // Called with mutex_ held; stopping PWM does not confirm the physical position.
    bool StopDoorLocked(bool disarm) {
        if (disarm) door_armed_ = false;
        if (door_deadline_ == 0) return !door_fault_;
        if (disarm) door_target_ = -1;
        bool ok = WriteDoorDutyLocked(0) == ESP_OK;
        if (!ok) {
            ledc_stop(door_mode_, door_channel_, 0);
            door_fault_ = true;
            door_armed_ = false;
            door_target_ = -1;
            ESP_LOGE(TAG, "Door PWM stop failed; servo disabled until reboot");
        }
        door_deadline_ = 0;
        return ok;
    }

    bool ArmDoor(bool remember = true) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (door_armed_ || door_fault_ || !door_pin_ok_ || !timer_ok_ || !network_available_) return false;
        if (!door_pwm_ready_) {
            ledc_timer_config_t t{};
            t.speed_mode = door_mode_;
            t.duty_resolution = LEDC_TIMER_14_BIT;
            t.timer_num = door_timer_;
            t.freq_hz = 50;
            t.clk_cfg = LEDC_AUTO_CLK;
            esp_err_t err = ledc_timer_config(&t);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Door ledc_timer_config: %s", esp_err_to_name(err));
                return false;
            }
            ledc_channel_config_t c{};
            c.gpio_num = door_pin_;
            c.speed_mode = door_mode_;
            c.channel = door_channel_;
            c.intr_type = LEDC_INTR_DISABLE;
            c.timer_sel = door_timer_;
            c.duty = 0;
            c.hpoint = 0;
            err = ledc_channel_config(&c);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Door ledc_channel_config: %s", esp_err_to_name(err));
                door_fault_ = true;
                return false;
            }
            door_pwm_ready_ = true;
            if (WriteDoorDutyLocked(0) != ESP_OK) {
                ledc_stop(door_mode_, door_channel_, 0);
                door_fault_ = true;
                return false;
            }
            ESP_LOGI(TAG, "Door PWM v2 initialized, GPIO12 @ %lu Hz",
                     static_cast<unsigned long>(ledc_get_freq(door_mode_, door_timer_)));
        }
        door_target_ = -1;
        door_armed_ = true;
        if(remember){saved_door_=true;SaveProfileLocked();}
        ESP_LOGI(TAG, "Door control armed; no motion commanded");
        return true;
    }

    ToolResult SetDoor(bool open) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!door_armed_ || door_fault_ || !network_available_ || !timer_ok_)
            return std::unexpected(std::string("Servo chưa sẵn sàng. Cấp quyền servo trên Web sau khi kiểm tra cơ khí và nguồn."));
        if (door_deadline_ != 0)
            return std::unexpected(std::string("Servo đang nhận xung; hãy đợi rồi thử lại."));
        const uint32_t pulse = open ? door_open_us_ : door_closed_us_;
        const uint32_t duty = (pulse * (1UL << 14) + 10000) / 20000;
        if (WriteDoorDutyLocked(duty) != ESP_OK) {
            ledc_stop(door_mode_, door_channel_, 0);
            door_fault_ = true;
            door_armed_ = false;
            door_target_ = -1;
            return std::unexpected(std::string("Lỗi PWM servo; đã khóa điều khiển đến khi khởi động lại."));
        }
        door_target_ = open ? 1 : 0;
        door_deadline_ = esp_timer_get_time() + door_limit_us_;
        ESP_LOGI(TAG, "Door target: %s", open ? "OPEN" : "CLOSED");
        return ReturnValue{std::string(open ? "Đã gửi lệnh MỞ cửa mô hình" : "Đã gửi lệnh ĐÓNG cửa mô hình") +
            "; chưa xác nhận vị trí thực. PWM tự ngắt sau khoảng 1,2 giây."};
    }

    int ReadGasLocked() {
        int value = -1;
        if (adc_ && adc_oneshot_read(adc_, ADC_CHANNEL_0, &value) != ESP_OK) value = -1;
        return value;
    }

    static bool GasValid(int v) { return v > 0 && v < 4095; }

    static void Debounce(bool desired, bool& state, unsigned& count) {
        if (desired == state) { count = 0; return; }
        if (++count >= 3) { state = desired; count = 0; }
    }

    bool WriteBuzzerLocked(bool on) {
        if (!buzzer_pin_ok_ || buzzer_fault_) return false;
        if (gpio_set_level(buzzer_pin_, on ? 1 : 0) != ESP_OK) {
            buzzer_fault_ = true;
            buzzer_on_ = false;
            gpio_set_level(buzzer_pin_, 0);
            ESP_LOGE(TAG, "Buzzer GPIO11 write failed");
            return false;
        }
        buzzer_on_ = on;
        return true;
    }

    ToolResult ConfigureAlarm(int flame, int threshold) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!network_available_ || !timer_ok_ || !buzzer_pin_ok_ || buzzer_fault_)
            return std::unexpected(std::string("Không thể lưu cảnh báo; kiểm tra GPIO11, mạng và timer."));
        if (alarm_armed_ && (gas_alarm_ || gas_fault_ || flame_alarm_ ||
            pump_demo_armed_ || on_[0] || on_[1] || on_[2] || buzzer_test_deadline_ ||
            (flame_active_ >= 0 && gpio_get_level(GPIO_NUM_2)==flame_active_) ||
            (gas_threshold_ >= 0 && (!GasValid(ReadGasLocked()) || ReadGasLocked() >= gas_threshold_ - gas_hysteresis_))))
            return std::unexpected(std::string("Giữ nguyên giám sát cũ: chỉ sửa ở trạng thái nền ổn định, không cảnh báo và đã tắt tải."));
        if (flame != -1 && (flame < 0 || flame > 1 || !flame_ok_ || gpio_get_level(GPIO_NUM_2) == flame))
            return std::unexpected(std::string("Hãy chọn mức kích hoạt DO đối lập với mức không kích ở điều kiện thử ban đầu."));
        if (threshold != -1) {
            const int raw = ReadGasLocked();
            if (threshold <= gas_hysteresis_ || threshold >= 4095 || !GasValid(raw) ||
                raw >= threshold - gas_hysteresis_)
                return std::unexpected(std::string("MQ-2 cần giá trị nền hợp lệ 1..4094, thấp hơn ngưỡng thử ít nhất 100. Sửa dây/chia áp và đo lại trước."));
        }
        if (!WriteBuzzerLocked(false)) return std::unexpected(std::string("GPIO còi lỗi."));
        gas_threshold_ = threshold;
        flame_active_ = flame;
        gas_alarm_ = gas_fault_ = flame_alarm_ = false;
        gas_count_ = flame_count_ = gas_valid_count_ = 0;
        buzzer_test_deadline_ = 0;
        alarm_armed_ = true;
        saved_alarm_=true; saved_flame_=flame; saved_gas_=threshold; SaveProfileLocked();
        ESP_LOGI(TAG, "Demo alert armed: gas=%d flame=%d GPIO11", threshold, flame);
        return ReturnValue{std::string("Đã bật giám sát tín hiệu mô hình, không phải thiết bị báo cháy/gas đạt chuẩn.")};
    }

    ToolResult DisableAlarm() {
        std::lock_guard<std::mutex> lock(mutex_);
        alarm_armed_ = false;
        saved_alarm_=false; saved_flame_=saved_gas_=-1; SaveProfileLocked();
        pump_demo_armed_ = false;
        gas_alarm_ = gas_fault_ = flame_alarm_ = false;
        gas_threshold_ = flame_active_ = -1;
        buzzer_test_deadline_ = 0;
        bool ok = WriteBuzzerLocked(false);
        if (auto_pump_running_ && !DriveLocked(2, false)) ok = false;
        if (!ok) return std::unexpected(std::string("Không xác nhận được đầu ra tắt. Ngắt nguồn còi/bơm."));
        return ReturnValue{std::string("Đã ngắt giám sát mô hình và còi.")};
    }

    ToolResult TestBuzzer() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!alarm_armed_ || !network_available_ || !timer_ok_ || buzzer_fault_ || !buzzer_pin_ok_)
            return std::unexpected(std::string("Chưa cấp quyền còi hoặc có lỗi GPIO."));
        buzzer_test_deadline_ = esp_timer_get_time() + 2000000;
        return ReturnValue{std::string("Đã yêu cầu thử còi khoảng 2 giây.")};
    }

    ToolResult ArmPumpDemo(bool repeated = false) {
        std::lock_guard<std::mutex> lock(mutex_);
        const int raw = ReadGasLocked();
        if (!network_available_ || !armed_ || !timer_ok_ || !alarm_armed_ || buzzer_fault_ ||
            gas_threshold_ < 0 || flame_active_ < 0 || !GasValid(raw) ||
            raw >= gas_threshold_ - gas_hysteresis_ || gas_alarm_ || gas_fault_ ||
            flame_alarm_ || gpio_get_level(GPIO_NUM_2) == flame_active_ || on_[2] || pump_demo_armed_)
            return std::unexpected(std::string("Chỉ cho phép một lần thử bơm khi relay/còi/sensor đã cấu hình, gas nền hợp lệ và DO lửa chưa kích hoạt."));
        pump_demo_armed_ = true;
        demo_session_deadline_ = repeated ? esp_timer_get_time()+demo_session_us_ : 0;
        demo_next_start_ = 0;
        demo_remaining_ = repeated ? demo_session_limit_ : 1;
        return ReturnValue{std::string(repeated ?
            "Phiên tự động mô hình 10 phút, tối đa 3 lần; chỉ tín hiệu giả lập, phải giám sát."
            : "Đã cho phép một lần thử bơm nước DC tối đa 5 giây bằng tín hiệu lửa giả lập.")};
    }

    ToolResult CancelPumpDemo() {
        std::lock_guard<std::mutex> lock(mutex_);
        pump_demo_armed_ = false;
        if (auto_pump_running_ && !DriveLocked(2, false))
            return std::unexpected(std::string("Lỗi tắt tín hiệu bơm. Ngắt nguồn tải."));
        return ReturnValue{std::string("Đã hủy chế độ bơm mô hình.")};
    }

    void TickAlarmLocked(int64_t now) {
        if (!alarm_armed_) {
            if (auto_pump_running_) DriveLocked(2, false);
            return;
        }
        const bool flame_before = flame_alarm_, gas_before = gas_alarm_, fault_before = gas_fault_;
        const int gas_sample = gas_threshold_ >= 0 ? ReadGasLocked() : -1;
        if (gas_threshold_ >= 0) {
            const int v = gas_sample;
            if (!GasValid(v)) {
                gas_fault_ = true;
                gas_valid_count_ = gas_count_ = 0;
            } else {
                if (gas_valid_count_ < 3) ++gas_valid_count_;
                if (gas_valid_count_ >= 3) gas_fault_ = false;
                Debounce(gas_alarm_ ? v >= gas_threshold_ - gas_hysteresis_ : v >= gas_threshold_,
                         gas_alarm_, gas_count_);
            }
        }
        if (flame_active_ >= 0 && flame_ok_)
            Debounce(gpio_get_level(GPIO_NUM_2) == flame_active_, flame_alarm_, flame_count_);

        if(!flame_before&&flame_alarm_) RecordLocked("flame",flame_active_);
        if(!gas_before&&gas_alarm_) RecordLocked("gas",gas_sample);
        if(!fault_before&&gas_fault_) RecordLocked("gas_fault",gas_sample);
        const bool gas_block = gas_alarm_ || gas_fault_;
        if(gas_block && armed_ && (on_[0]||on_[1]||on_[2])) {
            bool ok=AllOffLocked();
            if(!gas_before&&!fault_before) RecordActivityLocked("Tắt tải do tín hiệu gas","auto",ok,ok?"Đã gửi tín hiệu tắt":"Lỗi GPIO");
        }
        const bool gas_healthy_now = gas_threshold_ >= 0 && GasValid(gas_sample) &&
            gas_sample < gas_threshold_ - gas_hysteresis_ && !gas_block;
        const bool expired = demo_session_deadline_ && now >= demo_session_deadline_;
        if (pump_demo_armed_ && (!gas_healthy_now || buzzer_fault_ || !network_available_ || expired)) {
            pump_demo_armed_ = false;
            RecordActivityLocked("Dừng chế độ bơm tự động","auto",true,expired?"Hết phiên mô hình":"Điều kiện gas, mạng hoặc còi không hợp lệ");
        }
        if (auto_pump_running_ && (!flame_alarm_ || !gas_healthy_now || buzzer_fault_ || !network_available_ || expired)) {
            const bool stopped=DriveLocked(2, false);
            if (!stopped) pump_demo_armed_=false;
            RecordActivityLocked("Tắt bơm tự động","auto",stopped,stopped?"Tín hiệu kết thúc hoặc khóa bảo vệ":"Lỗi tín hiệu GPIO; ngắt nguồn tải");
        }
        if (pump_demo_armed_ && !flame_before && flame_alarm_) {
            const bool repeat=demo_session_deadline_!=0;
            if (!repeat) pump_demo_armed_=false;
            if (repeat && now < demo_next_start_) {
                RecordActivityLocked("Bỏ qua lần kích bơm","auto",false,"Đang nghỉ bơm; phải có cạnh tín hiệu mới sau thời gian nghỉ");
            } else if (network_available_ && armed_ && timer_ok_ && !on_[2] && gas_healthy_now &&
                !buzzer_fault_ && DriveLocked(2, true)) {
                auto_pump_running_ = true;
                pump_deadline_ = now + demo_pump_us_;
                demo_next_start_=now+demo_pump_us_+demo_cooldown_us_;
                if(demo_remaining_) --demo_remaining_;
                if(!demo_remaining_) pump_demo_armed_=false;
                ESP_LOGI(TAG, "Demo flame signal: pump ON for at most 5s");
                RecordActivityLocked("Bật bơm thử tối đa 5 giây","auto",true,"Tín hiệu mô hình, chưa xác nhận bơm vật lý");
            } else {
                pump_demo_armed_=false;
                RecordActivityLocked("Bật bơm tự động","auto",false,"Không đủ điều kiện hoặc lỗi GPIO");
            }
        }
        if (buzzer_test_deadline_ && now >= buzzer_test_deadline_) buzzer_test_deadline_ = 0;
        const bool warn = flame_alarm_ || gas_alarm_ || gas_fault_ || buzzer_test_deadline_ != 0;
        const bool pulse = warn && ((now / 250000) % 2 == 0);
        if (buzzer_on_ != pulse && !WriteBuzzerLocked(pulse)) {
            pump_demo_armed_ = false;
            if (auto_pump_running_) DriveLocked(2, false);
        }
    }

    void CheckPumpTimeout() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (armed_ && on_[2] && pump_deadline_ != 0 &&
            esp_timer_get_time() >= pump_deadline_) {
            if (DriveLocked(2, false)) { ESP_LOGI(TAG, "Pump timeout: output OFF"); RecordActivityLocked("Tự tắt máy bơm","auto",true,"Hết thời gian giới hạn"); }
            else ESP_LOGE(TAG, "Pump timeout: GPIO write failed");
        }
        if (door_deadline_ != 0 && esp_timer_get_time() >= door_deadline_) {
            if (StopDoorLocked(false)) ESP_LOGI(TAG, "Door PWM released");
        }
        TickAlarmLocked(esp_timer_get_time());
    }

    // First arming requires local authenticated setup; subsequent boots restore verified polarity.
    bool Arm(bool low, bool remember = true) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (armed_ || !relay_pins_ok_ || !network_available_ || !timer_ok_) return false;
        active_low_ = low;
        for (auto pin : pins_) {
            // Preload inactive output latch before switching direction.
            if (gpio_set_level(pin, Level(false)) != ESP_OK ||
                gpio_set_direction(pin, GPIO_MODE_OUTPUT) != ESP_OK) {
                for (auto p : pins_) {
                    gpio_set_level(p, Level(false));
                    gpio_set_direction(p, GPIO_MODE_INPUT);
                }
                return false;
            }
        }
        on_.fill(false);
        armed_ = true;
        if(remember){saved_relay_=low?0:1;SaveProfileLocked();}
        return true;
    }

    bool DisableRelays(){
        std::lock_guard<std::mutex> lock(mutex_);
        bool ok=!armed_||AllOffLocked();
        if(!ok)return false;
        armed_=false;saved_relay_=-1;return SaveProfileLocked();
    }
    ToolResult SetFans(bool on){
        std::lock_guard<std::mutex> lock(mutex_);
        if(!armed_||(on&&(!network_available_||(alarm_armed_&&(gas_alarm_||gas_fault_)))))
            return std::unexpected(std::string("Quạt chưa sẵn sàng hoặc đang có cảnh báo."));
        if(!DriveLocked(0,on)||!DriveLocked(1,on)){
            DriveLocked(0,false);DriveLocked(1,false);
            return std::unexpected(std::string("Lỗi tín hiệu quạt; đã yêu cầu tắt."));
        }
        return ReturnValue{std::string(on?"Đã gửi lệnh bật hai quạt":"Đã gửi lệnh tắt hai quạt")};
    }

    ToolResult SetDevice(std::string_view name, bool on) {
        const int i = Index(name);
        if (i < 0) return std::unexpected(std::string("Thiết bị không hợp lệ."));
        std::lock_guard<std::mutex> lock(mutex_);
        if (!armed_) return std::unexpected(std::string(
            "Relay chưa được bật quyền điều khiển. Hãy xác nhận mức kích trên Web."));
        if (on && !network_available_) return std::unexpected(std::string("Mạng đang ngắt; không bật tải."));
        if (i == 2 && on && !timer_ok_) return std::unexpected(std::string(
            "Không thể bật bơm: bộ định thời an toàn chưa hoạt động."));
        if (on && alarm_armed_ && (gas_alarm_ || gas_fault_))
            return std::unexpected(std::string("Đang cảnh báo tín hiệu gas hoặc lỗi đọc; không bật tải."));
        if (i == 2) pump_demo_armed_ = false;
        if (i == 2 && auto_pump_running_ && on)
            return std::unexpected(std::string("Bơm đang chạy chế độ thử tự động; đợi tự ngắt hoặc tắt bơm."));
        if (!DriveLocked(i, on)) return std::unexpected(std::string("Lỗi xuất tín hiệu GPIO."));
        return ReturnValue{std::string(name) + (on ? ": đã gửi tín hiệu BẬT" : ": đã gửi tín hiệu TẮT") +
            "; chưa có phản hồi vật lý." + ((i == 2 && on) ? " Bơm được đặt tự tắt sau khoảng 30 giây." : "")};
    }

    ToolResult AllOff() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!AllOffLocked()) return std::unexpected(std::string("Relay chưa sẵn sàng hoặc ghi GPIO thất bại."));
        return ReturnValue{std::string("Đã gửi tín hiệu TẮT cho ba relay; chưa có phản hồi vật lý.")};
    }

    std::string Status() {
        std::lock_guard<std::mutex> lock(mutex_);
        const int gas = ReadGasLocked();
        const int flame = flame_ok_ ? gpio_get_level(GPIO_NUM_2) : -1;
        char out[1100];
        snprintf(out, sizeof(out),
                 "{\"armed\":%s,\"relay_active_low\":%s,\"fan1\":%s,\"fan2\":%s,"
                 "\"pump\":%s,\"gas_raw\":%d,\"flame_do\":%d,\"pump_timer_ok\":%s,"
                 "\"sensor_calibrated\":false,\"physical_feedback\":false,"
                 "\"door_armed\":%s,\"door_target\":\"%s\",\"door_pulsing\":%s,\"door_fault\":%s,"
                 "\"alarm_armed\":%s,\"gas_threshold\":%d,\"gas_alarm\":%s,\"gas_fault\":%s,"
                 "\"flame_active\":%d,\"flame_alarm\":%s,\"buzzer_on\":%s,\"buzzer_fault\":%s,"
                 "\"pump_demo_armed\":%s,\"auto_pump_running\":%s,\"pump_auto_remaining\":%u,\"pump_auto_seconds\":%lld,\"pump_auto_cooldown\":%lld,\"profile_ok\":%s,\"history_rev\":%lu,\"history_count\":%u}",
                 Bool(armed_), Bool(active_low_), Bool(on_[0]), Bool(on_[1]),
                 Bool(on_[2]), gas, flame, Bool(timer_ok_), Bool(door_armed_),
                 door_target_ < 0 ? "unknown" : door_target_ == 1 ? "open" : "closed",
                 Bool(door_deadline_ != 0), Bool(door_fault_), Bool(alarm_armed_),
                 gas_threshold_, Bool(gas_alarm_), Bool(gas_fault_), flame_active_, Bool(flame_alarm_),
                 Bool(buzzer_on_), Bool(buzzer_fault_), Bool(pump_demo_armed_), Bool(auto_pump_running_),
                 pump_demo_armed_ ? demo_remaining_ : 0U,
                 (long long)(pump_demo_armed_ && demo_session_deadline_>esp_timer_get_time() ? (demo_session_deadline_-esp_timer_get_time()+999999)/1000000 : 0),
                 (long long)(pump_demo_armed_ && demo_next_start_>esp_timer_get_time() ? (demo_next_start_-esp_timer_get_time()+999999)/1000000 : 0),
                 Bool(profile_ok_), (unsigned long)history_rev_, (unsigned)log_count_);
        return out;
    }

    void RegisterTools() {
        auto& mcp = McpServer::GetInstance();
        PropertyList args;
        args.AddProperty(Property("device", kPropertyTypeString));
        args.AddProperty(Property("on", kPropertyTypeBoolean));
        mcp.AddTool("self.smarthome.set_device",
            "Điều khiển một tải DC mô hình. Bắt buộc có yêu cầu rõ ràng của người dùng; "
            "device chỉ nhận fan1 (quạt 1), fan2 (quạt 2), pump (máy bơm). "
            "on=true bật, on=false tắt. Bơm giới hạn 30 giây. "
            "Không tự bật tải khi có tín hiệu gas/lửa. Chỉ xác nhận tín hiệu GPIO, không khẳng định tải đã hoạt động.",
            args, [this](const PropertyList& p) -> ToolResult {
                auto name=p["device"].value<std::string>();bool on=p["on"].value<bool>();
                auto r=SetDevice(name,on);RecordActivity(DeviceLabel(name,on),"andy",bool(r),r?"Đã gửi tín hiệu GPIO":r.error());return r;
            });
        mcp.AddTool("self.smarthome.all_off",
            "Tắt cả hai quạt và máy bơm khi người dùng yêu cầu.",
            PropertyList(), [this](const PropertyList&) -> ToolResult { auto r=AllOff();RecordActivity("Tắt tất cả tải","andy",bool(r),r?"Đã gửi tín hiệu GPIO":r.error());return r; });
        PropertyList door_args;
        door_args.AddProperty(Property("open", kPropertyTypeBoolean));
        mcp.AddTool("self.smarthome.set_door",
            "Mở hoặc đóng cửa mô hình bằng servo SG90, chỉ khi người dùng yêu cầu rõ ràng. "
            "open=true là mở cửa, open=false là đóng cửa. Không tự mở, không tự đóng khi có gas/lửa. "
            "Chỉ xác nhận lệnh đã gửi, không có phản hồi vị trí. Không dùng cho cửa thật hoặc khóa an ninh.",
            door_args, [this](const PropertyList& p) -> ToolResult {
                bool open=p["open"].value<bool>();auto r=SetDoor(open);RecordActivity(open?"Mở cửa":"Đóng cửa","andy",bool(r),r?"Đã gửi tín hiệu PWM":r.error());return r;
            });
        mcp.AddTool("self.smarthome.status",
            "Đọc trạng thái lệnh relay, door_target (lệnh cuối cho servo, không phải vị trí thực), ADC thô MQ-2 (gas_raw 0..4095), mức DO cảm biến lửa "
            "(flame_do 0/1); -1 là lỗi đọc. MQ-2 chưa hiệu chuẩn, DO chưa xác định cực tính. "
            "Các cờ gas_alarm, flame_alarm, gas_fault là tín hiệu mô hình theo ngưỡng/cực tính do người dùng chọn trên Web; "
            "buzzer_on chỉ là lệnh GPIO, auto_pump_running là bơm thử nghiệm. "
            "Không suy ra ppm, có/không có gas/lửa hoặc an toàn môi trường chỉ từ các giá trị này.",
            PropertyList(), [this](const PropertyList&) -> ToolResult {
                return ReturnValue{Status()};
            });
    }

    static SmartHomeController& Self(httpd_req_t* r) {
        return *static_cast<SmartHomeController*>(r->user_ctx);
    }

    static esp_err_t Reply(httpd_req_t* r, const char* status, const char* type, const std::string& body) {
        httpd_resp_set_status(r, status);
        httpd_resp_set_type(r, type);
        httpd_resp_set_hdr(r, "Cache-Control", "no-store");
        httpd_resp_set_hdr(r, "X-Content-Type-Options", "nosniff");
        httpd_resp_set_hdr(r, "X-Frame-Options", "DENY");
        return httpd_resp_send(r, body.data(), body.size());
    }

    bool Authorized(httpd_req_t* r) {
        std::lock_guard<std::mutex> lock(key_mutex_);
        char key[33]{};
        if (web_key_.size() != 32 ||
            httpd_req_get_hdr_value_str(r, "X-Andy-Key", key, sizeof(key)) != ESP_OK ||
            strlen(key) != web_key_.size()) return false;
        unsigned diff = 0;
        for (size_t i = 0; i < web_key_.size(); ++i) diff |= static_cast<unsigned>(key[i] ^ web_key_[i]);
        return diff == 0;
    }

    static esp_err_t Unauthorized(httpd_req_t* r) {
        return Reply(r, "401 Unauthorized", "text/plain; charset=utf-8", "Nhập mã truy cập từ Serial Monitor.");
    }

    static esp_err_t Root(httpd_req_t* r) {
        httpd_resp_set_hdr(r, "Content-Security-Policy",
            "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'");
        return Reply(r, "200 OK", "text/html; charset=utf-8", kPage);
    }

    static esp_err_t Info(httpd_req_t* r) {
        auto& self = Self(r);
        return Reply(r, "200 OK", "application/json",
            std::string("{\"product\":\"andy-home-v2\",\"ui_version\":32,\"id\":\"") + self.device_id_ +
            "\",\"port\":8080}");
    }

    static esp_err_t GetStatus(httpd_req_t* r) {
        auto& self = Self(r);
        if (!self.Authorized(r)) return Unauthorized(r);
        return Reply(r, "200 OK", "application/json", self.Status());
    }

    static esp_err_t GetHistory(httpd_req_t* r) {
        auto& self=Self(r);
        if(!self.Authorized(r))return Unauthorized(r);
        return Reply(r,"200 OK","application/json",self.History());
    }

    static esp_err_t Command(httpd_req_t* r) {
        auto& self = Self(r);
        if (!self.Authorized(r)) return Unauthorized(r);
        if (r->content_len != 0)
            return Reply(r, "400 Bad Request", "text/plain", "Expected empty POST body.");
        char query[160]{}, op[24]{}, device[16]{}, state[12]{}, src[20]{}, batch[17]{};
        if (httpd_req_get_url_query_str(r, query, sizeof(query)) != ESP_OK ||
            httpd_query_key_value(query, "op", op, sizeof(op)) != ESP_OK) {
            return Reply(r, "400 Bad Request", "text/plain", "Missing or invalid command.");
        }
        std::string_view action(op);
        httpd_req_get_hdr_value_str(r,"X-Andy-Source",src,sizeof(src));
        const char* source=strcmp(src,"voice")==0?"voice":strcmp(src,"app")==0?"app":"web";
        if(httpd_query_key_value(query,"batch",batch,sizeof(batch))!=ESP_OK)batch[0]=0;
        for(char c:std::string_view(batch))if(!((c>='0'&&c<='9')||(c>='a'&&c<='f'))){batch[0]=0;break;}
        auto logged=[&](const char* label,bool ok,const std::string& detail)->esp_err_t{
            self.RecordActivity(label,source,ok,detail,batch);
            return ok?Reply(r,"200 OK","application/json",self.Status()):
                Reply(r,"409 Conflict","text/plain; charset=utf-8",detail);
        };
        if (action == "wifi_setup") {
            if (!self.RequestWifiSetup()) return Reply(r, "409 Conflict", "text/plain; charset=utf-8",
                "Không thể chuyển chế độ Wi-Fi; ngắt nguồn tải, kiểm tra lỗi và thử lại.");
            return Reply(r, "200 OK", "application/json", "{\"wifi_setup\":true}");
        }
        if (action == "rotate_key") {
            if (!self.RotatePairKey()) return Reply(r, "500 Internal Server Error", "text/plain; charset=utf-8",
                "Không lưu được mã mới. Mã hiện tại vẫn được giữ.");
            return Reply(r, "200 OK", "application/json", "{\"rotated\":true}");
        }
        if(action=="activity_clear"){self.ClearActivity();return Reply(r,"200 OK","application/json",self.Status());}
        if(action=="history_clear"){
            self.ClearHistory();
            return Reply(r,"200 OK","application/json",self.Status());
        }
        if(action=="disarm"){
            bool ok=self.DisableRelays();return logged("Khóa relay",ok,ok?"Đã khóa quyền điều khiển":"Không lưu được khóa relay hoặc lỗi GPIO. Ngắt nguồn tải.");
        }
        if(action=="fans"){
            if(httpd_query_key_value(query,"state",state,sizeof(state))!=ESP_OK ||
                (strcmp(state,"on")!=0&&strcmp(state,"off")!=0))
                return Reply(r,"400 Bad Request","text/plain","Invalid fan state.");
            auto result=self.SetFans(strcmp(state,"on")==0);
            return logged(strcmp(state,"on")==0?"Bật hai quạt":"Tắt hai quạt",bool(result),result?"Đã gửi tín hiệu GPIO":result.error());
        }
        if (action == "arm") {
            if (httpd_query_key_value(query, "state", state, sizeof(state)) != ESP_OK ||
                (strcmp(state, "low") != 0 && strcmp(state, "high") != 0))
                return Reply(r, "400 Bad Request", "text/plain", "Choose low or high.");
            bool ok=self.Arm(strcmp(state,"low")==0);
            return logged("Cấp quyền relay",ok,ok?"Đã nhận cấu hình":"Không thể cấp quyền hoặc đã cấp quyền. Khởi động lại để đổi mức kích.");
        }
        if (action == "alarm_config") {
            char flame_arg[8]{}, gas_arg[12]{};
            if (httpd_query_key_value(query, "flame", flame_arg, sizeof(flame_arg)) != ESP_OK ||
                httpd_query_key_value(query, "gas", gas_arg, sizeof(gas_arg)) != ESP_OK)
                return Reply(r, "400 Bad Request", "text/plain", "Missing alarm settings.");
            int flame = -1, threshold = -1;
            if (strcmp(flame_arg, "low") == 0) flame = 0;
            else if (strcmp(flame_arg, "high") == 0) flame = 1;
            else if (strcmp(flame_arg, "off") != 0)
                return Reply(r, "400 Bad Request", "text/plain", "Invalid flame polarity.");
            if (strcmp(gas_arg, "off") != 0) {
                char* end = nullptr;
                const long n = strtol(gas_arg, &end, 10);
                if (end == gas_arg || *end != '\0' || n <= gas_hysteresis_ || n >= 4095)
                    return Reply(r, "400 Bad Request", "text/plain", "Invalid gas threshold.");
                threshold = static_cast<int>(n);
            }
            auto result = self.ConfigureAlarm(flame, threshold);
            return logged("Cấu hình cảnh báo",bool(result),result?"Đã nhận cấu hình":result.error());
        } else if (action == "alarm_off" || action == "beep" || action == "pump_demo" || action == "pump_auto" || action == "pump_cancel") {
            auto result = action == "alarm_off" ? self.DisableAlarm() : action == "beep" ? self.TestBuzzer() :
                          action == "pump_demo" ? self.ArmPumpDemo() : action == "pump_auto" ? self.ArmPumpDemo(true) : self.CancelPumpDemo();
            const char* label=action=="alarm_off"?"Tắt giám sát":action=="beep"?"Thử còi":action=="pump_demo"?"Cho phép thử bơm":action=="pump_auto"?"Bật phiên bơm tự động":"Hủy thử bơm";
            return logged(label,bool(result),result?"ESP32 đã nhận lệnh":result.error());
        } else if (action == "door_arm") {
            bool ok=self.ArmDoor();return logged("Cấp quyền servo",ok,ok?"Đã cấp quyền":"Không thể cấp quyền servo. Kiểm tra nguồn, mạng và trạng thái.");
        } else if (action == "door_disable") {
            bool ok;
            {
                std::lock_guard<std::mutex> lock(self.mutex_);
                ok = self.StopDoorLocked(true);
                self.saved_door_=false; if(!self.SaveProfileLocked())ok=false;
            }
            return logged("Khóa servo",ok,ok?"Đã khóa servo":"Lỗi ngắt PWM. Ngắt nguồn servo và khởi động lại.");
        } else if (action == "door") {
            if (httpd_query_key_value(query, "state", state, sizeof(state)) != ESP_OK ||
                (strcmp(state, "open") != 0 && strcmp(state, "closed") != 0))
                return Reply(r, "400 Bad Request", "text/plain", "Invalid door position.");
            auto result = self.SetDoor(strcmp(state, "open") == 0);
            return logged(strcmp(state,"open")==0?"Mở cửa":"Đóng cửa",bool(result),result?"Đã gửi tín hiệu PWM":result.error());
        } else if (action == "off") {
            auto result = self.AllOff();
            return logged("Tắt tất cả tải",bool(result),result?"Đã gửi tín hiệu GPIO":result.error());
        } else if (action == "set") {
            if (httpd_query_key_value(query, "device", device, sizeof(device)) != ESP_OK ||
                httpd_query_key_value(query, "state", state, sizeof(state)) != ESP_OK ||
                (strcmp(state, "on") != 0 && strcmp(state, "off") != 0))
                return Reply(r, "400 Bad Request", "text/plain", "Invalid device or state.");
            auto result = self.SetDevice(device, strcmp(state, "on") == 0);
            return logged(DeviceLabel(device,strcmp(state,"on")==0),bool(result),result?"Đã gửi tín hiệu GPIO":result.error());
        } else {
            return Reply(r, "400 Bad Request", "text/plain", "Unknown command.");
        }
        return Reply(r, "200 OK", "application/json", self.Status());
    }

    static constexpr const char* kPage = R"HTML(<!doctype html>
<html lang="vi"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<title>Andy Home · V3.2</title>
<style>
:root{color-scheme:dark;--bg:#09131f;--panel:#142335;--panel2:#101c2b;--ink:#f4f7fd;--muted:#a1b2c6;--line:#2b3e54;--accent:#5de2d1;--blue:#72b9ff;--red:#ff8389;--amber:#f6c374;--nav:#101c2b;--shadow:0 16px 36px #0003;font:15px/1.45 -apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,Arial,sans-serif}
:root.light{color-scheme:light;--bg:#f1f6fa;--panel:#fff;--panel2:#e6eef5;--ink:#10273a;--muted:#536b80;--line:#d4e0e9;--accent:#007c71;--blue:#1464a6;--red:#af253e;--amber:#885700;--nav:#fff;--shadow:0 12px 30px #26496610}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink)}[hidden]{display:none!important}button,input,select{font:inherit;color:inherit}button{cursor:pointer;min-height:43px;border:1px solid var(--line);border-radius:12px;background:var(--panel2);padding:10px 14px;font-weight:650}button:disabled{opacity:.36;cursor:not-allowed}button:focus-visible,a:focus-visible,input:focus-visible,select:focus-visible{outline:2px solid var(--blue);outline-offset:2px}button.primary{background:var(--accent);color:var(--bg);border-color:transparent}button.outline{color:var(--accent)}button.danger{color:var(--red)}button.small{min-height:38px;padding:7px 12px;font-size:13px}input:not([type=checkbox]),select{background:var(--panel2);border:1px solid var(--line);border-radius:10px;padding:12px;max-width:100%;min-height:44px}input[type=password],input[type=number]{width:100%}input[type=checkbox]{accent-color:var(--accent);width:18px;height:18px;vertical-align:middle;margin:0 8px 0 0;flex-shrink:0}label.check{display:flex;align-items:flex-start;font-size:13px;color:var(--muted);gap:3px;margin:12px 0}p{margin:6px 0;color:var(--muted)}h1,h2,h3{margin:0;line-height:1.25}h1{font-size:clamp(26px,4vw,37px);letter-spacing:-.05em}h2{font-size:20px;letter-spacing:-.025em}h3{font-size:16px}a{color:var(--accent)}.shell{max-width:1160px;margin:auto;padding:22px 18px 110px}.top{display:flex;align-items:center;justify-content:space-between;gap:12px;margin:0 0 22px}.brand{display:flex;align-items:center;gap:10px}.mark{width:40px;height:40px;border-radius:13px;background:var(--accent);color:var(--bg);display:grid;place-items:center;font-size:23px;font-weight:900}.brand b{font-size:15px;letter-spacing:.01em}.brand small{display:block;color:var(--muted);font-size:12px}.pill{border:1px solid var(--line);border-radius:999px;padding:7px 10px;white-space:nowrap;color:var(--muted);font-size:12px;font-weight:700;display:inline-flex;align-items:center;gap:6px;background:var(--panel2)}.pill:before{content:"";width:8px;height:8px;border-radius:50%;background:currentColor}.pill.online{color:var(--accent)}.heading{display:flex;align-items:flex-end;justify-content:space-between;gap:12px;margin:20px 0 15px}.heading p{margin-bottom:0}.date{font-size:13px;color:var(--muted)}.hero{position:relative;overflow:hidden;border-radius:24px;padding:24px;background:linear-gradient(125deg,#123d4a,#1b2b46);color:#f6ffff;box-shadow:var(--shadow);border:1px solid #346578}.hero.alert{background:linear-gradient(125deg,#6b243c,#421d2b);border-color:#a54450}.hero.offline{background:linear-gradient(125deg,#243448,#192536);border-color:#415269}.hero .sup{font-size:12px;font-weight:700;color:#c1dce3;display:flex;align-items:center;gap:8px}.hero h2{font-size:25px;margin:8px 0;max-width:520px}.hero p{color:#cddde7;max-width:560px}.hero-grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:8px;margin-top:19px}.hero-grid>div{background:#07122145;border:1px solid #ffffff19;padding:10px;border-radius:12px;min-width:0}.hero-grid span{font-size:11px;color:#c3d1de;display:block}.hero-grid strong{font-size:14px;overflow-wrap:anywhere;display:block;margin-top:4px}.actions{display:flex;gap:8px;flex-wrap:wrap;align-items:center}.hero .actions{margin-top:14px}.hero button{background:#0c192c99;color:#e0ffff;border-color:#ffffff36}.section-title{display:flex;justify-content:space-between;align-items:center;gap:10px;margin:24px 0 12px}.section-title span{font-size:12px;color:var(--accent)}.quick{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:10px}.quick button{text-align:left;padding:14px;min-height:74px;background:var(--panel);box-shadow:var(--shadow)}.quick small{display:block;font-size:11px;font-weight:400;color:var(--muted);margin-top:4px}.ico{display:inline-grid;place-items:center;width:40px;height:40px;border-radius:13px;background:var(--panel2);color:var(--blue);font-size:21px;margin-bottom:12px;flex-shrink:0}.ico.warn{color:var(--amber)}.ico.fire{color:var(--red)}.ico.good{color:var(--accent)}.grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:12px}.card{background:var(--panel);border:1px solid var(--line);padding:18px;border-radius:19px;box-shadow:var(--shadow);min-width:0}.sensor-head{display:flex;gap:12px;align-items:center}.sensor-head .ico{margin:0}.value{font-size:31px;letter-spacing:-.06em;font-weight:750;margin:14px 0 4px;color:var(--accent)}.value small{font-size:12px;color:var(--muted);letter-spacing:0;font-weight:500}.meter{height:8px;margin:13px 0 6px;background:var(--panel2);border-radius:20px;overflow:hidden}.meter i{display:block;height:100%;border-radius:20px;background:var(--amber);width:0;transition:width .25s}.muted{font-size:12px;color:var(--muted)}.card.warn{border-color:var(--red)}.device .device-head{display:flex;justify-content:space-between;align-items:flex-start}.device .state{font-size:17px;font-weight:750;margin:6px 0 13px;overflow-wrap:anywhere;color:var(--accent)}.state.off{color:var(--muted)}.device .actions{display:grid;grid-template-columns:1fr 1fr}.device .actions button{width:100%;min-width:0;padding:10px 7px}.device{min-height:168px}.device.active{border-color:var(--accent)}.device.active .ico{color:var(--accent)}.setup-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:12px}.setup-grid .card h2{margin-bottom:10px}.setup-grid .card label:not(.check){display:block;color:var(--muted);margin:10px 0 5px;font-size:13px}.setup-grid .card .actions{margin-top:12px}.setup-grid .card .muted{margin:9px 0}.log{display:grid;gap:10px;margin-top:14px}.log .entry{display:flex;gap:13px;align-items:center;background:var(--panel);border:1px solid var(--line);padding:15px;border-radius:15px}.log .entry .ico{margin:0}.entry-main{min-width:0;flex:1}.entry time{display:block;font-size:12px;color:var(--muted);margin-top:4px}.chips{display:flex;gap:8px;flex-wrap:wrap}.chips button.selected{border-color:var(--accent);color:var(--accent)}.statusbox{position:fixed;z-index:4;left:50%;transform:translateX(-50%);bottom:83px;width:min(calc(100% - 32px),600px);border:1px solid var(--line);background:var(--panel);padding:12px 15px;border-radius:13px;box-shadow:var(--shadow);font-size:13px;overflow-wrap:anywhere}.statusbox:empty{display:none}nav{position:fixed;bottom:0;left:0;right:0;background:var(--nav);border-top:1px solid var(--line);z-index:5;padding:8px 10px calc(8px + env(safe-area-inset-bottom));display:flex;justify-content:center;gap:8px}nav button{min-height:55px;background:none;border:0;color:var(--muted);width:100%;max-width:205px;padding:5px 3px;display:grid;justify-items:center;gap:1px;font-size:12px;font-weight:600}nav button strong{font-size:21px;line-height:1.15}nav button.selected{color:var(--accent);background:var(--panel);border-radius:14px}.empty{padding:20px;text-align:center;color:var(--muted);border:1px dashed var(--line);border-radius:15px}.details{margin:8px 0}.details summary{cursor:pointer;color:var(--muted);font-size:13px}.details[open] summary{margin-bottom:10px}#setupPrompt{color:var(--amber);margin:12px 0;font-size:13px}#wifihelp{border-left:3px solid var(--accent);padding-left:10px}#profilewarn{color:var(--amber)}.dot{display:block;width:10px;height:10px;border-radius:50%;background:var(--muted);margin:6px}
@media(min-width:820px){.shell{padding:30px 34px 110px}.home-layout{display:grid;grid-template-columns:1.1fr 1fr;gap:24px;align-items:start}.home-layout .section-title:first-child{margin-top:0}.devices{grid-template-columns:repeat(4,minmax(0,1fr))}.card{padding:20px}.hero{padding:28px}.top{margin-bottom:32px}}@media(max-width:500px){.shell{padding:16px 14px 105px}.hero{padding:18px}.hero h2{font-size:22px}.grid.sensors,.setup-grid{grid-template-columns:1fr}.quick{gap:7px}.quick button{padding:11px 8px;font-size:13px}.card{padding:15px}.hero-grid>div{padding:8px}.hero-grid strong{font-size:12px}.device .state{font-size:15px}.statusbox{bottom:77px}}
.activity-stats{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:9px}.activity-stats .card{padding:14px}.activity-stats strong{display:block;font-size:25px;margin-top:5px}.ok-color{color:var(--accent)}.bad-color{color:var(--red)}.activity-status{border-radius:999px;padding:5px 9px;border:1px solid var(--line);font-size:12px;white-space:nowrap;font-weight:700}.activity-status.ok{color:var(--accent)}.activity-status.bad{color:var(--red)}.activity-row{align-items:flex-start!important}.activity-row h3{overflow-wrap:anywhere}.activity-row p{overflow-wrap:anywhere}.activity-row .entry-main{flex:1}.activity-head{display:flex;justify-content:space-between;gap:6px;flex-wrap:wrap}.activity-row .ico{flex-shrink:0}.nav-mini{font-size:11px!important}@media(max-width:380px){nav{gap:2px;padding-left:3px;padding-right:3px}nav button{font-size:10px}.activity-row{padding:12px!important}.activity-stats .card{padding:10px}.activity-status{font-size:11px}}
</style></head><body><main class="shell">
<header class="top"><div class="brand"><div class="mark">A</div><div><b>Andy Home</b><small>ESP32-S3 · V3.2</small></div></div><span id="connection" class="pill">Chưa kết nối</span></header>
<div id="home" class="view">
<div class="heading"><div><p id="date" class="date"></p><h1 id="greeting">Ngôi nhà của bạn</h1></div><button id="settingsShortcut" class="small">Cài đặt</button></div>
<div class="home-layout"><div>
<div id="hero" class="hero offline"><div class="sup" id="heroCaption">TRẠNG THÁI MÔ HÌNH</div><h2 id="heroTitle">Chưa kết nối với Andy</h2><p id="heroText">Ghép nối để đọc dữ liệu thực từ ESP32.</p><div class="hero-grid"><div><span>DO lửa</span><strong id="heroFlame">—</strong></div><div><span>Gas · ADC</span><strong id="heroGas">—</strong></div><div><span>Giám sát</span><strong id="heroMonitor">—</strong></div></div><div class="actions"><button id="heroBeep" disabled>Thử còi 2 giây</button><button id="heroOff" disabled>Tắt tải</button></div></div>
<p id="setupPrompt" hidden>Thiết lập phần cứng một lần ở Cài đặt trước khi điều khiển.</p>
<div class="section-title"><h2>Ngữ cảnh nhanh</h2></div><div class="quick">
<button id="homeFans" disabled>Về nhà<small>Bật 2 quạt</small></button><button id="homeAway" disabled>Rời nhà<small>Tắt 3 relay</small></button><button id="homeSleep" disabled>Đi ngủ<small>Tắt 3 relay</small></button></div></div>
<div><div class="section-title"><h2>Cảm biến</h2><span>Dữ liệu trực tiếp</span></div><div class="grid sensors">
<article class="card" id="gasCard"><div class="sensor-head"><span class="ico warn">≈</span><div><h3>MQ-2 · Khí gas</h3><p class="muted" id="gasLabel">ADC thô, chưa hiệu chuẩn</p></div></div><div class="value"><span id="gas">—</span></div><div class="meter"><i id="gasBar"></i></div><p class="muted" id="gasLimit">Chưa đặt ngưỡng</p></article>
<article class="card" id="flameCard"><div class="sensor-head"><span class="ico fire">◉</span><div><h3>Cảm biến lửa</h3><p class="muted" id="flameLabel">Tín hiệu số · GPIO2</p></div></div><div class="value" id="flame">—</div><p class="muted" id="flamePolarity">Chưa xác minh mức kích</p></article>
</div><p class="muted">Đây là mô hình học tập, không phải hệ báo cháy/gas đạt chuẩn. ADC không phải ppm.</p>
<div class="section-title"><h2>Thiết bị</h2><button id="toDevices" class="small outline">Điều khiển</button></div><div class="grid" id="summaryGrid"><article class="card"><h3>Hai quạt</h3><div class="value" id="fanCount">—</div><p class="muted">Lệnh đã gửi</p></article><article class="card"><h3>Máy bơm</h3><div class="value" id="pumpSummary">—</div><p class="muted">Tự ngắt ≤30 giây</p></article></div></div></div><div class="section-title"><h2>Hoạt động gần đây</h2><button id="toActivity" class="small outline">Xem tất cả</button></div><div id="recentActivity" class="log"><p class="empty">Chưa kết nối.</p></div></div>
<div id="devices" class="view" hidden>
<div class="heading"><div><h1>Thiết bị</h1><p>Điều khiển trực tiếp · GPIO</p></div></div>
<div class="actions"><button id="fansOn" class="outline" disabled>Bật hai quạt</button><button id="fansOff" disabled>Tắt hai quạt</button><button id="off" class="danger" disabled>Tắt tất cả tải</button></div>
<div class="section-title"><h2>Điều khiển</h2><span>Không có phản hồi vật lý</span></div>
<div class="grid devices">
<article class="card device" id="cardfan1"><div class="device-head"><span class="ico">↻</span><span class="dot"></span></div><h3>Quạt 1</h3><p class="muted">GPIO8 · IN1</p><div class="state" id="fan1">—</div><div class="actions"><button data-dev="fan1" data-state="on" disabled>Bật</button><button data-dev="fan1" data-state="off" disabled>Tắt</button></div></article>
<article class="card device" id="cardfan2"><div class="device-head"><span class="ico">↻</span><span class="dot"></span></div><h3>Quạt 2</h3><p class="muted">GPIO9 · IN2</p><div class="state" id="fan2">—</div><div class="actions"><button data-dev="fan2" data-state="on" disabled>Bật</button><button data-dev="fan2" data-state="off" disabled>Tắt</button></div></article>
<article class="card device" id="cardpump"><div class="device-head"><span class="ico">♢</span><span class="dot"></span></div><h3>Máy bơm</h3><p class="muted">GPIO10 · IN3 · ≤30s</p><div class="state" id="pump">—</div><div class="actions"><button data-dev="pump" data-state="on" disabled>Bật</button><button data-dev="pump" data-state="off" disabled>Tắt</button></div></article>
<article class="card device" id="carddoor"><div class="device-head"><span class="ico">▯</span><span class="dot"></span></div><h3>Cửa mô hình</h3><p class="muted">SG90 · GPIO12</p><div class="state" id="doorstate">—</div><div class="actions"><button id="dooropen" disabled>Mở</button><button id="doorclose" disabled>Đóng</button></div></article>
</div>
<div class="section-title"><h2>Bơm tự động mô hình</h2></div><article class="card"><p id="pumpdemostate">—</p><p id="pumpreason" class="muted">Chưa kết nối.</p><p class="muted">Phiên tự động có giám sát 10 phút, tối đa 3 lần kích mới, mỗi lần tối đa 5 giây và nghỉ ít nhất 20 giây. Chỉ nước DC thấp áp và tín hiệu giả lập, không dùng lửa/gas thật. Không khôi phục phiên sau khi khởi động.</p><label class="check"><input type="checkbox" id="pumpverified">Đã kiểm tra bơm có nước, relay và nguồn tải.</label><div class="actions"><button id="pumpauto" class="primary" disabled>Bật bơm tự động mô hình</button><button id="pumpdemo" disabled>Thử một lần</button><button id="pumpcancel" class="danger" disabled>Hủy thử</button></div></article>
</div>
<div id="alerts" class="view" hidden>
<div class="heading"><div><h1>Nhật ký cảnh báo</h1><p>32 sự kiện gần nhất trên ESP32</p></div><button id="clearHistory" class="small danger" disabled>Xóa</button></div>
<div class="card"><h3 id="alertstate">Chưa kết nối</h3><p id="alarmstatus">—</p><div class="actions"><button id="beeptest" disabled>Thử còi 2 giây</button><button id="toAlarm" class="outline">Cài đặt giám sát</button></div></div>
<div class="section-title"><h2>Sự kiện</h2></div><div class="chips" id="filters"><button data-filter="all" class="selected">Tất cả</button><button data-filter="flame">Lửa</button><button data-filter="gas">Gas</button><button data-filter="gas_fault">Lỗi ADC</button></div><div id="historyList" class="log"><p class="empty">Chưa kết nối.</p></div><p class="muted">Nhật ký đồng bộ giữa các máy đang kết nối, được làm mới khi ESP32 khởi động lại. Không phải hồ sơ an toàn.</p></div>
<div id="activity" class="view" hidden>
<div class="heading"><div><h1>Hoạt động</h1><p>Lệnh đã xử lý trên ESP32 · đồng bộ trực tiếp</p></div><button id="clearActivity" class="small danger" disabled>Xóa</button></div>
<div class="activity-stats"><article class="card"><p class="muted">Gần nhất</p><strong id="actTotal">—</strong></article><article class="card"><p class="muted">Đã nhận</p><strong class="ok-color" id="actOk">—</strong></article><article class="card"><p class="muted">Từ chối</p><strong class="bad-color" id="actBad">—</strong></article></div>
<div class="section-title"><h2>Nhật ký thực thi</h2><span id="actLive">Chưa kết nối</span></div>
<div class="chips"><button data-act-filter="all" class="selected">Tất cả</button><button data-act-filter="voice">Giọng nói</button><button data-act-filter="web">Web</button><button data-act-filter="app">App</button><button data-act-filter="andy">Andy</button><button data-act-filter="auto">Tự động</button><button data-act-filter="failed">Từ chối</button></div>
<div id="activityList" class="log"><p class="empty">Chưa kết nối.</p></div>
<p class="muted">Lưu tối đa 32 lệnh trên RAM ESP32, mất khi khởi động lại. Đã nhận là kết quả thực thi phía ESP32, không xác nhận tải vận hành vật lý. Các lệnh chưa gửi hoặc mất mạng chỉ hiển thị trên thiết bị gửi.</p></div>
<div id="settings" class="view" hidden>
<div class="heading"><div><h1>Cài đặt</h1><p>Mạng, phần cứng và cảnh báo</p></div></div>
<div class="setup-grid">
<article class="card"><h2>Kết nối thiết bị</h2><p id="deviceurl">Đang đọc tên thiết bị…</p><label for="key">Mã ghép nối từ Serial Monitor</label><input id="key" type="password" autocomplete="off" maxlength="32" placeholder="32 ký tự HEX"><label class="check"><input type="checkbox" id="remember">Ghi nhớ trên máy cá nhân</label><div class="actions"><button id="connect" class="primary">Kết nối</button><button id="logout" class="danger">Quên mã</button></div><p id="access">Chưa xác thực</p><p class="muted">Wi-Fi tin cậy; HTTP nội bộ không mã hóa. Không mở cổng ra Internet.</p><div class="actions"><button id="wifisetup" disabled>Đổi Wi-Fi</button><button id="rotatekey" class="danger" disabled>Đổi mã ghép nối</button></div><div id="wifihelp" hidden><p>Chuyển điện thoại/PC sang Wi-Fi Xiaozhi, mở <a href="http://192.168.4.1/">192.168.4.1</a>, nhập Wi-Fi 2,4 GHz mới, kết nối lại mạng mới và tìm Andy.</p></div></article>
<article class="card" id="setup"><h2>Relay · thiết lập một lần</h2><p id="relaystate">Chưa kết nối.</p><p class="muted">Ngắt tải, xác minh điện áp logic và điện trở kéo trạng thái tắt khi reset. Quyền đã kiểm tra được lưu, tải luôn khởi động ở trạng thái tắt.</p><label for="polarity">Mức kích relay</label><select id="polarity"><option value="">Chọn sau khi kiểm tra</option><option value="low">LOW bật</option><option value="high">HIGH bật</option></select><label class="check"><input type="checkbox" id="verified">Đã kiểm tra tương thích 3.3V, cực tính, nguồn và ngắt tải.</label><div class="actions"><button id="arm" class="primary" disabled>Lưu & bật quyền</button><button id="disarm" class="danger" disabled>Khóa relay</button></div></article>
<article class="card"><h2>Servo SG90</h2><p id="dooraccess">—</p><p class="muted">GPIO12 · nguồn 5V riêng, GND chung. Chỉ dùng cho cửa mô hình. PWM khoảng 1,2s; không xác nhận vị trí thật. Không tự mở khi khởi động.</p><label class="check"><input type="checkbox" id="doorverified">Đã kiểm tra servo không tải, nguồn và hành trình.</label><div class="actions"><button id="doorarm" class="primary" disabled>Lưu & bật quyền</button><button id="doordisable" class="danger" disabled>Khóa servo</button></div></article>
<article class="card" id="alarmSetup"><h2>Giám sát · GPIO11</h2><p id="alertSetupStatus">—</p><label for="flamecfg">Mức kích DO lửa đã xác minh</label><select id="flamecfg"><option value="off">Tắt / chưa xác minh</option><option value="low">LOW (0)</option><option value="high">HIGH (1)</option></select><label for="gascfg">Ngưỡng ADC thử MQ-2 (101–4094)</label><input id="gascfg" type="number" min="101" max="4094" step="1" placeholder="Bỏ trống = tắt"><p class="muted">Nền phải hợp lệ, thấp hơn ngưỡng ít nhất 100. Không dùng giá trị ppm giả. Chỉ thử tín hiệu mô phỏng.</p><label class="check"><input type="checkbox" id="alarmverified">Đã kiểm tra driver còi HIGH, cảm biến và nguồn.</label><p id="alarmeditnote" class="muted"></p><div class="actions"><button id="alarmarm" class="primary" disabled>Lưu & bật giám sát</button><button id="alarmreset" hidden>Hoàn tác</button><button id="alarmoff" class="danger" disabled>Tắt giám sát</button></div></article>
<article class="card"><h2>Giao diện</h2><p>Chọn kiểu hiển thị trên thiết bị này.</p><div class="chips"><button id="darkTheme" class="selected">Tối</button><button id="lightTheme">Sáng</button></div></article>
<article class="card"><h2>Hệ thống</h2><p>Andy V3.2 · ESP32-S3 N16R8</p><p>Đồng bộ LAN · cùng Wi-Fi</p><p class="muted">Hai quạt, bơm DC, cửa SG90, MQ-2, DO lửa và còi. Không thêm chân hoặc thiết bị giả.</p><p id="profilewarn" hidden>Không lưu được cấu hình. Kiểm tra lại sau khi khởi động.</p></article>
</div></div>
<div id="message" class="statusbox" role="status" aria-live="polite"></div>
</main><nav aria-label="Điều hướng"><button data-page="home" class="selected"><strong>⌂</strong>Trang chủ</button><button data-page="devices"><strong>▦</strong>Thiết bị</button><button data-page="alerts"><strong>♧</strong>Cảnh báo</button><button data-page="activity" class="nav-mini"><strong>≡</strong>Hoạt động</button><button data-page="settings"><strong>⚙</strong>Cài đặt</button></nav>
<script>
const el=id=>document.getElementById(id);
let key='',connected=false,busy=false,refreshing=false,wifiSwitching=false,state=null,page='home',filter='all',logs=[],activity=[],actFilter='all',historyRev=-1,historyBusy=false,lastMessage=0,alarmDraft=false,commandRev=0;
const $all=s=>Array.from(document.querySelectorAll(s));
const text=(id,value)=>{el(id).textContent=value};
function message(s){text('message',s);lastMessage=Date.now();}
function navigate(next){page=next;for(const n of ['home','devices','alerts','activity','settings'])el(n).hidden=n!==page;$all('[data-page]').forEach(b=>b.classList.toggle('selected',b.dataset.page===page));window.scrollTo(0,0);if(['home','alerts','activity'].includes(page))loadHistory(true);}
function theme(light){document.documentElement.classList.toggle('light',light);el('lightTheme').classList.toggle('selected',light);el('darkTheme').classList.toggle('selected',!light);try{localStorage.setItem('andy-theme',light?'light':'dark')}catch(e){}}
function controls(){
  const s=state||{}, lock=busy||!connected||wifiSwitching, gasBlock=s.gas_alarm||s.gas_fault;const armed=!!s.armed,door=!!s.door_armed,alarm=!!s.alarm_armed;
  el('arm').disabled=lock||armed||!el('verified').checked||!el('polarity').value;
  el('disarm').disabled=lock||!armed;
  ['off','heroOff','homeAway','homeSleep','fansOff'].forEach(id=>el(id).disabled=lock||!armed);
  ['fansOn','homeFans'].forEach(id=>el(id).disabled=lock||!armed||gasBlock);
  $all('[data-dev]').forEach(b=>b.disabled=lock||!armed||(b.dataset.state==='on'&&(gasBlock||(b.dataset.dev==='pump'&&(!s.pump_timer_ok||s.auto_pump_running)))));
  el('doorarm').disabled=lock||door||s.door_fault||!el('doorverified').checked;
  el('doordisable').disabled=lock||!door;
  el('dooropen').disabled=el('doorclose').disabled=lock||!door||s.door_pulsing||s.door_fault;
  const editingBlocked=alarm&&(s.gas_alarm||s.gas_fault||s.flame_alarm||s.pump_demo_armed||s.pump||s.fan1||s.fan2);
  el('alarmarm').disabled=lock||s.buzzer_fault||!el('alarmverified').checked||editingBlocked||(alarm&&!alarmDraft);
  el('alarmarm').textContent=alarm?'Lưu thay đổi':'Lưu & bật giám sát';
  el('alarmreset').hidden=!alarmDraft;el('alarmreset').disabled=lock;
  el('gascfg').disabled=el('flamecfg').disabled=lock;
  text('alarmeditnote',editingBlocked?'Tắt tải, kết thúc phiên thử và đợi tín hiệu nền ổn định trước khi sửa.':alarmDraft?'Đang nhập — dữ liệu trực tiếp không ghi đè. Bấm Lưu thay đổi khi xong.':'Có thể sửa ngưỡng khi giám sát đang bật.');
  el('alarmoff').disabled=lock||!alarm;
  el('beeptest').disabled=el('heroBeep').disabled=lock||!alarm||s.buzzer_fault;
  const why=pumpBlock(s);
  el('pumpdemo').disabled=el('pumpauto').disabled=lock||!!why||!el('pumpverified').checked;
  text('pumpreason',!connected?'Chưa kết nối.':why||(!el('pumpverified').checked?'Xác nhận đã kiểm tra mô hình để bật phiên thử.':'Sẵn sàng nhận tín hiệu giả lập mới.'));
  el('pumpcancel').disabled=lock||(!s.pump_demo_armed&&!s.auto_pump_running);
  el('wifisetup').disabled=el('rotatekey').disabled=el('clearHistory').disabled=el('clearActivity').disabled=lock;
}
function pumpBlock(s){
 if(!s.armed)return 'Relay chưa được cấp quyền.';
 if(!s.pump_timer_ok)return 'Bộ định thời bơm chưa sẵn sàng.';
 if(!s.alarm_armed)return 'Chưa bật giám sát.';
 if(s.gas_threshold<0)return 'Chưa lưu ngưỡng MQ-2 trong Cài đặt.';
 if(s.gas_fault||!(s.gas_raw>0&&s.gas_raw<4095))return 'ADC MQ-2 lỗi hoặc ngoài dải.';
 if(s.gas_alarm||s.gas_raw>=s.gas_threshold-100)return 'Tín hiệu gas chưa về mức nền thử.';
 if(s.flame_active<0||s.flame_do<0)return 'Chưa xác minh tín hiệu DO lửa.';
 if(s.flame_alarm||s.flame_do===s.flame_active)return 'Đợi tín hiệu lửa giả lập ngừng trước khi bắt đầu phiên.';
 if(s.buzzer_fault)return 'GPIO còi lỗi.';
 if(s.pump_demo_armed||s.auto_pump_running)return 'Phiên thử đang hoạt động.';
 if(s.pump)return 'Tắt bơm thủ công trước khi thử tự động.';
 return '';
}
function syncAlarmSettings(s){
 if(!s)return;
 el('flamecfg').value=s.flame_active<0?'off':s.flame_active?'high':'low';
 el('gascfg').value=s.gas_threshold<0?'':String(s.gas_threshold);
}
async function request(path,method='GET'){const r=await fetch(path,{method,headers:{'X-Andy-Key':key,'X-Andy-Source':typeof navigator!=='undefined'&&navigator.userAgent.includes('AndyAndroid/')?'app':'web'},cache:'no-store'});if(!r.ok){const e=Error(await r.text());e.status=r.status;throw e;}return r.json();}
function show(s){
  state=s;connected=true;
  text('connection','Đã kết nối');el('connection').classList.toggle('online',true);text('access','Đã kết nối');
  const gas=s.gas_raw>=0?s.gas_raw+' / 4095':'Chưa đọc',flame=s.flame_do<0?'Chưa đọc':s.flame_do?'HIGH (1)':'LOW (0)';
  text('gas',gas);text('flame',flame);el('gasBar').style.width=Math.max(0,Math.min(100,(s.gas_raw/4095)*100))+'%';
  text('gasLimit',s.gas_threshold>=0?'Ngưỡng thử: '+s.gas_threshold:'Chưa đặt ngưỡng');text('flamePolarity',s.flame_active>=0?'Mức kích: '+(s.flame_active?'HIGH (1)':'LOW (0)'):'Chưa xác minh mức kích');
  text('gasLabel',s.gas_fault?'Lỗi đọc / ngoài dải':s.gas_alarm?'ADC vượt ngưỡng thử':'ADC thô, chưa hiệu chuẩn');text('flameLabel',s.flame_alarm?'Tín hiệu DO đang kích hoạt':'Tín hiệu số · GPIO2');
  el('gasCard').classList.toggle('warn',!!(s.gas_alarm||s.gas_fault));el('flameCard').classList.toggle('warn',!!s.flame_alarm);
  const warnings=[];if(s.gas_fault)warnings.push('Lỗi đọc MQ-2');if(s.gas_alarm)warnings.push('ADC gas vượt ngưỡng');if(s.flame_alarm)warnings.push('Tín hiệu DO lửa kích hoạt');if(s.buzzer_fault)warnings.push('Lỗi GPIO còi');
  const alert=warnings.length>0;el('hero').classList.toggle('alert',alert);el('hero').classList.toggle('offline',false);
  text('heroCaption',alert?'CẢNH BÁO MÔ HÌNH':'ANDY ĐANG TRỰC TUYẾN');
  text('heroTitle',alert?'Có tín hiệu cần kiểm tra':s.alarm_armed?'Đang giám sát tín hiệu':'Andy sẵn sàng kết nối');
  text('heroText',alert?warnings.join(' · '):s.alarm_armed?'Chưa có tín hiệu vượt ngưỡng đã cấu hình.':'Thiết lập cảm biến trong Cài đặt.');
  text('heroGas',s.gas_raw>=0?s.gas_raw:'—');text('heroFlame',s.flame_do<0?'—':s.flame_do?'HIGH':'LOW');text('heroMonitor',s.alarm_armed?'Đang bật':'Chưa bật');
  text('alertstate',alert?warnings.join(' · '):s.alarm_armed?'Chưa có tín hiệu cảnh báo':'Chưa bật giám sát');
  const alarmLine=(s.alarm_armed?'Giám sát đang bật':'Giám sát chưa bật')+(s.buzzer_fault?' · lỗi còi':s.buzzer_on?' · GPIO còi đang bật':'');
  text('alarmstatus',alarmLine);text('alertSetupStatus',alarmLine);text('pumpdemostate',s.auto_pump_running?'Bơm thử đang chạy (≤5s)':s.pump_demo_armed?(s.pump_auto_seconds>0?'Đang chờ tín hiệu · còn '+s.pump_auto_remaining+' lần / '+s.pump_auto_seconds+' giây'+(s.pump_auto_cooldown>0?' · nghỉ '+s.pump_auto_cooldown+' giây':''):'Đã cho phép một lần thử'):'Tự động chưa bật / đã kết thúc');
  text('relaystate',s.armed?'Đã cấp quyền · '+(s.relay_active_low?'LOW bật':'HIGH bật'):'Relay chưa cấp quyền');
  if(s.armed)el('polarity').value=s.relay_active_low?'low':'high';
  if(!alarmDraft&&document.activeElement!==el('gascfg')&&document.activeElement!==el('flamecfg'))syncAlarmSettings(s);
  for(const n of ['fan1','fan2','pump']){text(n,!s.armed?'Chưa cấp quyền':s[n]?'BẬT':'TẮT');el(n).classList.toggle('off',!s[n]);el('card'+n).classList.toggle('active',!!s[n]);}
  text('fanCount',s.armed?((s.fan1?1:0)+(s.fan2?1:0))+'/2':'—');text('pumpSummary',s.armed?(s.pump?'BẬT':'TẮT'):'—');
  text('dooraccess',s.door_fault?'Lỗi servo · cần reset an toàn':s.door_armed?'Đã cấp quyền servo':'Servo chưa cấp quyền');
  text('doorstate',(s.door_target==='open'?'Lệnh MỞ':s.door_target==='closed'?'Lệnh ĐÓNG':'Chưa có lệnh')+(s.door_pulsing?' · PWM':''));
  el('carddoor').classList.toggle('active',s.door_target==='open');el('setupPrompt').hidden=!!s.armed&&!!s.alarm_armed;el('profilewarn').hidden=s.profile_ok!==false;
  if(s.history_rev!==historyRev&&['home','alerts','activity'].includes(page))loadHistory(false);
  controls();
}
function fail(e){connected=false;state=null;text('connection','Mất kết nối');el('connection').classList.toggle('online',false);text('access','Mất kết nối / chưa xác thực');el('hero').classList.toggle('offline',true);el('hero').classList.toggle('alert',false);text('heroCaption','NGOẠI TUYẾN');text('heroTitle','Không có dữ liệu trực tiếp');text('heroText','Kiểm tra Wi-Fi hoặc ghép nối lại.');for(const n of ['fan1','fan2','pump','gas','flame','doorstate','dooraccess','alarmstatus','alertstate','pumpdemostate','heroGas','heroFlame','heroMonitor','fanCount','pumpSummary','relaystate','alertSetupStatus','gasLabel','flameLabel','gasLimit','flamePolarity'])text(n,'—');el('gasBar').style.width='0%';for(const n of ['gasCard','flameCard'])el(n).classList.toggle('warn',false);for(const n of ['cardfan1','cardfan2','cardpump','carddoor'])el(n).classList.toggle('active',false);logs=[];activity=[];historyRev=-1;renderHistory();renderActivity();controls();if(e)message(e.message);}
async function refresh(){if(!key||busy||refreshing||wifiSwitching)return;refreshing=true;const current=key,rev=commandRev;try{const s=await request('/api/status');if(key!==current||busy||rev!==commandRev)return;show(s);if(el('remember').checked)try{localStorage.setItem('andy-pair-key',key)}catch(e){};}catch(e){if(key===current&&!busy&&rev===commandRev){if(e.status===401){forget();message('Mã ghép nối không đúng hoặc đã đổi.');navigate('settings')}else fail(e);}}finally{refreshing=false}}
function forget(){alarmDraft=false;commandRev++;key='';el('key').value='';el('remember').checked=false;try{localStorage.removeItem('andy-pair-key')}catch(e){}fail(Error('Đã quên mã trên thiết bị này.'));}
async function wifiSetup(){if(!connected||busy||wifiSwitching)return;if(!confirm('Ngắt nguồn tải. Andy sẽ tắt tải và chuyển sang Wi-Fi cấu hình. Tiếp tục?'))return;busy=true;controls();try{await request('/api/command?op=wifi_setup','POST');wifiSwitching=true;fail(null);el('wifihelp').hidden=false;message('Kết nối Wi-Fi Xiaozhi rồi mở trang cấu hình.');navigate('settings')}catch(e){message(e.message)}finally{busy=false;controls()}}
async function rotateKey(){if(!connected||busy)return;if(!confirm('Các thiết bị sẽ cần mã mới in trên Serial Monitor. Tiếp tục?'))return;busy=true;controls();try{await request('/api/command?op=rotate_key','POST');forget();message('Đã đổi mã. Đọc mã mới trong Serial Monitor.');navigate('settings')}catch(e){message(e.message)}finally{busy=false;controls()}}
async function command(q){if(!connected||busy)return false;commandRev++;busy=true;controls();try{show(await request('/api/command?'+new URLSearchParams(q),'POST'));message('Đã nhận kết quả từ Andy.');return true;}catch(e){const m=e.message;try{show(await request('/api/status'));message(m)}catch(ex){fail(ex);message(m)}return false;}finally{busy=false;controls()}}
function renderHistory(){const root=el('historyList');root.replaceChildren();const list=connected?logs.filter(e=>filter==='all'||e.kind===filter):[];if(!list.length){const p=document.createElement('p');p.className='empty';p.textContent=connected?'Chưa có sự kiện phù hợp.':'Chưa kết nối.';root.append(p);return;}for(const e of list){const row=document.createElement('article');row.className='entry';const i=document.createElement('span');i.className='ico '+(e.kind==='flame'?'fire':'warn');i.textContent=e.kind==='flame'?'◉':'!';const content=document.createElement('div');content.className='entry-main';const h=document.createElement('h3');h.textContent=({flame:'Tín hiệu lửa kích hoạt',gas:'ADC gas vượt ngưỡng',gas_fault:'Lỗi đọc MQ-2'})[e.kind]||'Sự kiện mô hình';const p=document.createElement('p');p.textContent=e.kind==='flame'?'Mức DO: '+e.value:'ADC thô: '+e.value;const t=document.createElement('time');t.textContent=e.epoch>0?new Date(e.epoch*1000).toLocaleString('vi-VN'):'Sau khởi động '+e.uptime+' giây';content.append(h,p,t);row.append(i,content);root.append(row);}}
function renderActivity(){
 const list=connected?activity:[],ok=list.filter(e=>e.ok===true).length;
 text('actTotal',connected?list.length:'—');text('actOk',connected?ok:'—');text('actBad',connected?list.length-ok:'—');text('actLive',connected?'Đồng bộ ESP32':'Chưa kết nối');
 const sources={voice:'Giọng nói điện thoại',web:'Web',app:'App điện thoại',andy:'Trợ lý Andy',auto:'Tự động'};
 function fill(root,rows){
   root.replaceChildren();
   if(!rows.length){const p=document.createElement('p');p.className='empty';p.textContent=connected?'Chưa có lệnh phù hợp.':'Chưa kết nối.';root.append(p);return;}
   for(const e of rows){
     const row=document.createElement('article');row.className='entry activity-row';
     const ico=document.createElement('span');ico.className='ico '+(e.ok?'good':'fire');ico.textContent=e.ok?'✓':'×';
     const main=document.createElement('div');main.className='entry-main';
     const head=document.createElement('div');head.className='activity-head';
     const title=document.createElement('h3');title.textContent=e.label||'Lệnh';
     const badge=document.createElement('span');badge.className='activity-status '+(e.ok?'ok':'bad');badge.textContent=e.ok?'Đã nhận':'Từ chối';head.append(title,badge);
     const info=document.createElement('p');info.textContent=e.detail||'';
     const tm=document.createElement('time');tm.textContent=(sources[e.source]||'ESP32')+' · '+(e.epoch>0?new Date(e.epoch*1000).toLocaleString('vi-VN'):'Sau khởi động '+e.uptime+' giây')+(e.batch?' · Nhóm '+e.batch.slice(-4):'');
     main.append(head,info,tm);row.append(ico,main);root.append(row);
   }
 }
 fill(el('recentActivity'),list.slice(0,3));
 fill(el('activityList'),list.filter(e=>actFilter==='all'||(actFilter==='failed'?!e.ok:e.source===actFilter)));
}
async function loadHistory(force){if(!connected||historyBusy||(!force&&state&&state.history_rev===historyRev))return;historyBusy=true;const current=key,rev=state?.history_rev;try{const data=await request('/api/history');if(key===current&&connected){logs=Array.isArray(data.events)?data.events:[];activity=Array.isArray(data.activity)?data.activity:[];historyRev=rev;renderHistory();renderActivity()}}catch(e){if(key===current)message('Không đọc được nhật ký: '+e.message)}finally{historyBusy=false}}
el('connect').onclick=()=>{key=el('key').value.trim().toLowerCase();if(!/^[a-f0-9]{32}$/.test(key)){key='';message('Mã phải có 32 ký tự HEX.');return;}message('');wifiSwitching=false;if(!el('remember').checked)try{localStorage.removeItem('andy-pair-key')}catch(e){}refresh()};
el('logout').onclick=forget;el('wifisetup').onclick=wifiSetup;el('rotatekey').onclick=rotateKey;
el('remember').onchange=()=>{try{if(!el('remember').checked)localStorage.removeItem('andy-pair-key');else if(connected&&key)localStorage.setItem('andy-pair-key',key)}catch(e){}};
for(const n of ['verified','polarity','doorverified','alarmverified','pumpverified'])el(n).onchange=controls;
el('arm').onclick=()=>command({op:'arm',state:el('polarity').value});
el('disarm').onclick=()=>command({op:'disarm'});el('off').onclick=el('heroOff').onclick=el('homeAway').onclick=el('homeSleep').onclick=()=>command({op:'off'});
el('fansOn').onclick=el('homeFans').onclick=()=>command({op:'fans',state:'on'});el('fansOff').onclick=()=>command({op:'fans',state:'off'});
el('doorarm').onclick=()=>command({op:'door_arm'});el('doordisable').onclick=()=>command({op:'door_disable'});el('dooropen').onclick=()=>command({op:'door',state:'open'});el('doorclose').onclick=()=>command({op:'door',state:'closed'});
for(const n of ['gascfg','flamecfg']){el(n).oninput=el(n).onchange=()=>{alarmDraft=true;controls()};}
el('alarmreset').onclick=()=>{alarmDraft=false;syncAlarmSettings(state);controls()};
el('alarmarm').onclick=async()=>{const raw=el('gascfg').value.trim();if(raw&&(!/^\d+$/.test(raw)||Number(raw)<101||Number(raw)>4094)){message('Ngưỡng ADC không hợp lệ.');return;}
 if(await command({op:'alarm_config',flame:el('flamecfg').value,gas:raw||'off'})){alarmDraft=false;syncAlarmSettings(state);controls()}
};
el('alarmoff').onclick=()=>command({op:'alarm_off'});el('beeptest').onclick=el('heroBeep').onclick=()=>command({op:'beep'});el('pumpdemo').onclick=()=>command({op:'pump_demo'});el('pumpauto').onclick=()=>command({op:'pump_auto'});el('pumpcancel').onclick=()=>command({op:'pump_cancel'});
$all('[data-dev]').forEach(b=>b.onclick=()=>command({op:'set',device:b.dataset.dev,state:b.dataset.state}));
$all('[data-page]').forEach(b=>b.onclick=()=>navigate(b.dataset.page));el('toDevices').onclick=()=>navigate('devices');el('settingsShortcut').onclick=el('toAlarm').onclick=()=>navigate('settings');
$all('[data-filter]').forEach(b=>b.onclick=()=>{filter=b.dataset.filter;$all('[data-filter]').forEach(x=>x.classList.toggle('selected',x===b));renderHistory()});
el('toActivity').onclick=()=>navigate('activity');
$all('[data-act-filter]').forEach(b=>b.onclick=()=>{actFilter=b.dataset.actFilter;$all('[data-act-filter]').forEach(x=>x.classList.toggle('selected',x===b));renderActivity()});
el('clearActivity').onclick=async()=>{if(confirm('Xóa nhật ký hoạt động trên Andy cho mọi thiết bị?')&&await command({op:'activity_clear'}))loadHistory(true)};
el('clearHistory').onclick=async()=>{if(confirm('Xóa nhật ký cảnh báo trên Andy cho mọi thiết bị?')&&await command({op:'history_clear'}))loadHistory(true)};
el('darkTheme').onclick=()=>theme(false);el('lightTheme').onclick=()=>theme(true);
const d=new Date();text('date',d.toLocaleDateString('vi-VN',{weekday:'long',day:'numeric',month:'long',year:'numeric'}));text('greeting',d.getHours()<12?'Chào buổi sáng':d.getHours()<18?'Chào buổi chiều':'Chào buổi tối');
controls();
setInterval(()=>{if(key&&!wifiSwitching)refresh();if(lastMessage&&Date.now()-lastMessage>7000){text('message','');lastMessage=0;}},1000);
(async()=>{try{const r=await fetch('/api/info',{cache:'no-store'});if(r.ok){const data=await r.json();text('deviceurl','http://'+data.id+'.local:8080');}}catch(e){}try{theme(localStorage.getItem('andy-theme')==='light');const saved=localStorage.getItem('andy-pair-key');if(saved&&/^[a-f0-9]{32}$/.test(saved)&&!key){el('key').value=saved;el('remember').checked=true;el('connect').click();}}catch(e){}})();
</script></body></html>)HTML";

public:
    void SetWifiSetupCallback(std::function<void()> cb) { wifi_setup_callback_ = std::move(cb); }

    bool RequestWifiSetup() {
        if (!wifi_setup_callback_) return false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (wifi_setup_pending_) return false;
            if (armed_ && !AllOffLocked()) return false;
            if (!StopDoorLocked(true)) return false;
            pump_demo_armed_ = false;
            armed_ = false;
            network_available_ = false;
            wifi_setup_pending_ = true;
        }
        if (xTaskCreate([](void* arg) {
                auto* self = static_cast<SmartHomeController*>(arg);
                vTaskDelay(pdMS_TO_TICKS(900)); // allow HTTP response before disconnect
                self->wifi_setup_callback_();
                vTaskDelete(nullptr);
            }, "andy_wifi_setup", 4096, this, 2, nullptr) != pdPASS) {
            std::lock_guard<std::mutex> lock(mutex_);
            wifi_setup_pending_ = false;
            network_available_ = true;
            return false;
        }
        return true;
    }

    void Init() {
        gpio_config_t relays{};
        relays.pin_bit_mask = (1ULL << 8) | (1ULL << 9) | (1ULL << 10);
        relays.mode = GPIO_MODE_INPUT;
        relay_pins_ok_ = gpio_config(&relays) == ESP_OK;

        ESP_LOGI(TAG, "Andy Smart Home V3 SG90 PWM (GPIO12)");
        gpio_config_t buzzer{};
        buzzer.pin_bit_mask = 1ULL << buzzer_pin_;
        buzzer.mode = GPIO_MODE_INPUT;
        buzzer.pull_down_en = GPIO_PULLDOWN_ENABLE;
        buzzer_pin_ok_ = gpio_config(&buzzer) == ESP_OK &&
            gpio_set_level(buzzer_pin_, 0) == ESP_OK &&
            gpio_set_direction(buzzer_pin_, GPIO_MODE_OUTPUT) == ESP_OK;
        if (!buzzer_pin_ok_) ESP_LOGE(TAG, "Buzzer GPIO11 config failed");
        gpio_config_t door{};
        door.pin_bit_mask = 1ULL << door_pin_;
        door.mode = GPIO_MODE_INPUT;
        door.pull_down_en = GPIO_PULLDOWN_ENABLE;
        const esp_err_t door_gpio_err = gpio_config(&door);
        door_pin_ok_ = door_gpio_err == ESP_OK;
        if (!door_pin_ok_) ESP_LOGE(TAG, "Door GPIO12 config: %s", esp_err_to_name(door_gpio_err));

        gpio_config_t flame{};
        flame.pin_bit_mask = 1ULL << 2;
        flame.mode = GPIO_MODE_INPUT;
        flame_ok_ = gpio_config(&flame) == ESP_OK;

        adc_oneshot_unit_init_cfg_t unit{};
        unit.unit_id = ADC_UNIT_1;
        if (adc_oneshot_new_unit(&unit, &adc_) == ESP_OK) {
            adc_oneshot_chan_cfg_t channel{};
            channel.atten = ADC_ATTEN_DB_12;
            channel.bitwidth = ADC_BITWIDTH_12;
            if (adc_oneshot_config_channel(adc_, ADC_CHANNEL_0, &channel) != ESP_OK) {
                adc_oneshot_del_unit(adc_);
                adc_ = nullptr;
            }
        } else {
            adc_ = nullptr;
        }

        esp_timer_create_args_t timer{};
        timer.callback = [](void* arg) { static_cast<SmartHomeController*>(arg)->CheckPumpTimeout(); };
        timer.arg = this;
        timer.dispatch_method = ESP_TIMER_TASK;
        timer.name = "andy_pump";
        if (esp_timer_create(&timer, &pump_timer_) == ESP_OK) {
            timer_ok_ = esp_timer_start_periodic(pump_timer_, 250000) == ESP_OK;
        }
        RegisterTools();
    }

    // Called only after the STA connects; separate port from XiaoZhi provisioning.
    void StartWeb(const std::string& ip) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            network_available_ = true;
            wifi_setup_pending_ = false;
        }
        RestoreProfile();
        if (server_) return;
        if (!InitIdentity() || !LoadPairKey()) {
            ESP_LOGE(TAG, "Cannot load persistent pairing key/identity; refusing web server");
            return;
        }
        httpd_config_t config = HTTPD_DEFAULT_CONFIG();
        config.server_port = 8080;
        config.ctrl_port = 32769;
        config.stack_size = 6144;
        config.max_open_sockets = 4;
        config.lru_purge_enable = true;
        config.recv_wait_timeout = 3;
        config.send_wait_timeout = 3;
        if (httpd_start(&server_, &config) != ESP_OK) {
            server_ = nullptr;
            ESP_LOGE(TAG, "Web server could not start");
            return;
        }
        const auto route = [this](const char* path, httpd_method_t method, esp_err_t (*handler)(httpd_req_t*)) {
            httpd_uri_t uri{};
            uri.uri = path;
            uri.method = method;
            uri.handler = handler;
            uri.user_ctx = this;
            return httpd_register_uri_handler(server_, &uri) == ESP_OK;
        };
        if (!(route("/", HTTP_GET, Root) && route("/api/status", HTTP_GET, GetStatus) &&
              route("/api/command", HTTP_POST, Command) && route("/api/info", HTTP_GET, Info) &&
              route("/api/history", HTTP_GET, GetHistory))) {
            httpd_stop(server_);
            server_ = nullptr;
            ESP_LOGE(TAG, "Web routes could not be registered");
            return;
        }
        StartDiscovery();
        ESP_LOGI(TAG, "Web: http://%s:8080", ip.c_str());
        {
            std::lock_guard<std::mutex> lock(key_mutex_);
            ESP_LOGI(TAG, "Local pairing key (persistent, private): %s", web_key_.c_str());
        }
    }

    void NetworkLost() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            network_available_ = false;
            pump_demo_armed_ = false;
            if (armed_) AllOffLocked();
            StopDoorLocked(true);
        }
        if (server_) {
            httpd_stop(server_);
            server_ = nullptr;
        }
    }
};

