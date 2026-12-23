# Andy Smart Home — ESP32-S3 N16R8, 128×64

Phiên bản mô hình học tập, một ESP32-S3, không dùng ESP8266. Giữ cấu hình bread-compact-wifi-128x64 của XiaoZhi; build tiếng Việt, WakeNet Hi Andy. AI cần dịch vụ XiaoZhi theo tài khoản hiện có.

## Đấu dây (chỉ tải DC điện áp thấp)

Giữ các GPIO mic 4/5/6, ampli 7/15/16, OLED 41/42. Các GPIO trong bảng sau đã đối chiếu với config.h của board; cần đọc chữ chân thực tế và xác nhận không có phần cứng khác dùng chung.

| Chức năng | GPIO |
|---|---:|
| IN1 relay: quạt 1 | 8 |
| IN2 relay: quạt 2 | 9 |
| IN3 relay: bơm | 10 |
| IN4 relay | bỏ trống |
| SG90 tín hiệu | 12 (nguồn ngoài 5V, GND chung) |
| MQ-2 AO | 1 (qua mạch chia áp khi cấp 5V) |
| Cảm biến lửa DO | 2 (đầu ra chỉ 3,3V) |

**Trước khi nạp và thử:** Ngắt nguồn các tải và relay (hoặc ngắt IN). Không sử dụng 220V. Kiểm tra relay tương thích logic 3,3V; nếu không, dùng driver/cách ly phù hợp. Cần điện trở kéo phần cứng về mức không kích cho từng IN tương ứng polarity thực tế, kể cả khi reset. SW không thể đảm bảo relay không nháy khi reset/boot. Nguồn 5V đủ dòng, nối GND chung theo thiết kế module. Nguồn tải đúng định mức. Không dùng GPIO cấp nguồn động cơ, bổ sung phần dập xung ngược phù hợp. Không chạy bơm khô.

MQ-2 chạy 5V đúng thông số module thông dụng; nếu AO tối đa 5V, chia áp 10k nối tiếp và 10k xuống GND (điểm giữa nối GPIO1) để tối đa khoảng 2,5V, đo trước khi cắm. Nếu thử cấp 3,3V, số đọc chỉ minh họa, không đáng tin để kết luận khí gas. DO lửa chỉ đọc mức LOW/HIGH, chưa xác định cực tính. Không thử khí gas thật hoặc tạo lửa để kiểm tra mô hình. Không tự động kích quạt, bơm hoặc relay khi thấy tín hiệu gas/lửa. Không thay thế hệ báo cháy/gas đạt chuẩn.

## Build / nạp

Workflow **Build Andy Smart Home** chỉ chạy đúng biến thể OLED 128×64 khi push nhánh andy-smarthome-servo; có thể chạy thủ công trên nhánh này. ESP-IDF 6.1, flash 16MB, PSRAM Octal, vi-VN, wn9_hiandy_tts2. Tải artifact ZIP nếu tất cả bước thành công. Giữ firmware Builder gốc để khôi phục. Chỉ sử dụng merged-binary.bin với công cụ nạp phù hợp cho binary gộp tại địa chỉ 0x0. Nạp có thể thay đổi dữ liệu Wi-Fi/cấu hình, cần cấu hình lại. Không flash nếu chưa kiểm tra bo, pin và đã ngắt tải. 

## Web

1. Sau khi nạp, kết nối lại Wi-Fi 2,4 GHz nếu cần. Mở Serial Monitor ở 115200 baud; tìm dòng AndyHome "Web: http://...:8080" và "Local access key".
2. Trên điện thoại cùng Wi-Fi tin cậy, nhập địa chỉ được in (có :8080). Sao chép mã HEX 32 ký tự vào Web và bấm Kết nối. Mã thay đổi sau mỗi lần khởi động. Không chia sẻ mã hoặc chuyển tiếp cổng ra Internet. HTTP nội bộ không mã hóa: chỉ dùng mạng tin cậy.
3. Relay chưa cấp quyền sau mỗi boot. Với tải đã ngắt, kiểm tra mức kích (LOW/HIGH) và logic 3,3V cùng điện trở kéo trạng thái TẮT, chọn đúng trên Web, tích xác nhận và bấm Cấp quyền điều khiển. Thử từng kênh không tải trước, xác minh relay thực tế; khi an toàn mới đấu tải DC. Khởi động lại để chọn lại mức kích.
4. Thử báo trạng thái, bật/tắt từng tải bằng Web, sau đó bằng giọng nói "Hi Andy, bật quạt số một". Bơm được lập trình tự tắt sau khoảng 30 giây; không thay thế bảo vệ phần cứng. Khi mất kết nối Wi-Fi, firmware gửi tín hiệu tắt các relay. Không có cảm biến phản hồi vật lý, trạng thái là tín hiệu đã gửi chứ không chứng minh tải đang chạy.

## MCP tools

- self.smarthome.set_device: device fan1/fan2/pump, on true/false.
- self.smarthome.all_off: tắt các tải.
- self.smarthome.status: trạng thái lệnh và ADC/DO thô, không hiệu chuẩn.
- Mã gốc điều khiển đèn mẫu GPIO18 đã bỏ để không nhầm với tải mô hình.
- self.smarthome.set_door: open=true mở cửa mô hình, open=false đóng cửa mô hình; không có phản hồi vị trí.
- LED RGB, đèn và ESP8266 không được đưa vào bản này.

## SG90 cửa mô hình

Dây vàng/cam tín hiệu vào GPIO12, dây đỏ vào nguồn ngoài 5V phù hợp đủ dòng cho servo (không cấp qua 3V3 ESP32); dây nâu vào GND chung. Không tự ý nối chung hai đường 5V của các nguồn. Tắt nguồn trước khi đấu. Kiểm tra tương thích tín hiệu 3,3V của servo, nếu không thì dùng bộ đệm logic thích hợp. Chỉ cho mô hình cửa nhẹ, không dùng khóa/cửa thật. Thử không gắn tay truyền động trước. Khi đã kiểm tra, trên web tích ô xác nhận và bấm Cấp quyền servo; riêng biệt với quyền relay. Không phát xung đến khi có lệnh rõ ràng. Mở/đóng bằng web hoặc giọng nói "Hi Andy, mở cửa" / "Hi Andy, đóng cửa". PWM LEDC 50 Hz, 1,0 ms đóng và 1,5 ms mở (vị trí thử bảo thủ; không phải góc tuyệt đối; chỉnh cơ khí sau khi test). Tự ngắt PWM sau khoảng 1,2–1,45 s để không giữ lực; không có phản hồi vị trí. Ngắt Wi-Fi sẽ ngắt PWM và khóa quyền servo; không tự di chuyển. Nút Ngắt quyền servo dừng phát PWM khi đang chạy. Không tự điều khiển servo theo gas/lửa. Không chạm vào cơ cấu quay; ngắt nguồn nếu kẹt/rung/nóng. Khởi động lại có thể phát sinh chuyển động ngoài dự kiến từ phần cứng servo; không có fail-safe phần cứng.
