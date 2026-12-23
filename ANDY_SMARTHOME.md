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
| Còi chủ động qua driver HIGH | 11 |
| MQ-2 AO | 1 (qua mạch chia áp khi cấp 5V) |
| Cảm biến lửa DO | 2 (đầu ra chỉ 3,3V) |

**Trước khi nạp và thử:** Ngắt nguồn các tải và relay (hoặc ngắt IN). Không sử dụng 220V. Kiểm tra relay tương thích logic 3,3V; nếu không, dùng driver/cách ly phù hợp. Cần điện trở kéo phần cứng về mức không kích cho từng IN tương ứng polarity thực tế, kể cả khi reset. SW không thể đảm bảo relay không nháy khi reset/boot. Nguồn 5V đủ dòng, nối GND chung theo thiết kế module. Nguồn tải đúng định mức. Không dùng GPIO cấp nguồn động cơ, bổ sung phần dập xung ngược phù hợp. Không chạy bơm khô.

MQ-2 chạy 5V đúng thông số module thông dụng; nếu AO tối đa 5V, chia áp 10k nối tiếp và 10k xuống GND (điểm giữa nối GPIO1) để tối đa khoảng 2,5V, đo trước khi cắm. Nếu thử cấp 3,3V, số đọc chỉ minh họa, không đáng tin để kết luận khí gas. DO lửa chỉ đọc mức LOW/HIGH, chưa xác định cực tính. Không thử khí gas thật hoặc tạo lửa để kiểm tra mô hình. Không tự động kích quạt, bơm hoặc relay khi thấy tín hiệu gas/lửa. Không thay thế hệ báo cháy/gas đạt chuẩn.

## Build / nạp

Workflow **Build Andy Smart Home Full** chỉ chạy đúng biến thể OLED 128×64 khi push nhánh andy-smarthome-full; có thể chạy thủ công trên nhánh này. ESP-IDF 6.1, flash 16MB, PSRAM Octal, vi-VN, wn9_hiandy_tts2. Tải artifact ZIP nếu tất cả bước thành công. Giữ firmware Builder gốc để khôi phục. Chỉ sử dụng merged-binary.bin với công cụ nạp phù hợp cho binary gộp tại địa chỉ 0x0. Nạp có thể thay đổi dữ liệu Wi-Fi/cấu hình, cần cấu hình lại. Không flash nếu chưa kiểm tra bo, pin và đã ngắt tải. 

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

## Bản Andy Full: còi và bơm thử nghiệm

- IN3 của relay nối GPIO10. Tiếp điểm COM/NO chỉ dùng với bơm DC điện áp thấp đúng định mức và nguồn đủ dòng; không đấu 220V, không đưa dòng tải qua ESP32. Khi ngắt hoàn toàn nguồn, nối dương nguồn bơm qua COM3, NO3 tới dương bơm; âm bơm tới âm nguồn bơm. Dùng bảo vệ xung ngược phù hợp loại bơm DC. Bơm ngập nước theo yêu cầu của hãng và khay thử cách ly các mạch điện.
- GPIO11 là tín hiệu điều khiển còi chủ động (active buzzer) qua driver/transistor/mạch tương thích 3,3V logic kích HIGH. Cần điện trở kéo về GND để tắt trong lúc reset; nguồn còi đúng điện áp/dòng ghi trên linh kiện, GND chung. Không cấp còi chưa rõ dòng trực tiếp từ GPIO. Nếu là còi thụ động cần mạch/PWM khác; bản này chọn còi chủ động. 
- MQ-2 đang có thể đọc 4095 (max ADC 12 bit), không kết luận gas. Cần cấp nguồn đúng chuẩn module và đo/chia áp an toàn trước khi sử dụng; với AO tối đa 5 V dùng 10k/10k để điểm giữa tối đa 2,5 V rồi đo bằng đồng hồ trước khi cắm GPIO1. Không chuyển VCC lên 5V trong khi AO nối thẳng ESP32. Số đọc raw vẫn không phải ppm, không hiệu chuẩn. Cảm biến lửa DO phải 3,3V và xác minh mức kích hoạt. Không dùng gas thật, ngọn lửa thật hoặc nguồn nhiệt để kiểm tra.
- Mỗi lần khởi động, quyền relay, servo, còi và bơm thử nghiệm đều chưa cấp. Trong web, mục Cảnh báo mô hình: chọn cực tính DO lửa đối lập mức nghỉ, chọn ngưỡng ADC thử chỉ sau khi giá trị nền ổn định hợp lệ (101–4094, nền thấp hơn ngưỡng ít nhất 100), hoặc tắt từng sensor. Tích xác nhận phần cứng đã kiểm tra. Bật giám sát; thử còi hai giây. Còi phát nhịp khi DO lửa đã kích, ADC vượt ngưỡng hoặc lỗi ADC khi giám sát gas đã bật. Lọc ba mẫu 250ms; có hysteresis gas 100 mức. Còi tiếp tục giám sát tại chỗ khi mất Wi-Fi, nhưng không phải thiết bị an toàn.
- Bơm thử nghiệm: cả relay, còi, hai sensor phải được cấu hình và nền gas hợp lệ, flame chưa kích. Chỉ thử trong khay nước DC, không có lửa thật hoặc gas thật; cho phép một lần thử trên web, đưa tín hiệu DO mô phỏng bằng nguồn logic 3,3V phù hợp (ngắt DO sensor trước khi nối tín hiệu giả; không chập hai đầu ra). Khi DO kích ổn định, bơm chạy tối đa 5 giây, tự hủy quyền thử và không tự khởi động lại. Ngắt sớm nếu mất Wi-Fi, DO hết kích, gas vượt ngưỡng hay lỗi sensor/còi. Nút Hủy thử bơm hoặc Tắt tất cả tải hủy chế độ tự động; chế độ thủ công vẫn giới hạn 30 giây. Không được tự dùng nước dập cháy điện, dầu/mỡ hoặc gas; đây không phải hệ báo cháy/chữa cháy thật. Không để vận hành không người giám sát.
- Trạng thái được lấy từ lệnh GPIO, không có phản hồi vật lý. Code không thay thế thiết bị bảo vệ, công tắc cắt nguồn, cảm biến hay hệ thống được chứng nhận.

## Android và Windows

- Máy tính Windows: mở Edge/Chrome đến http://IP_ESP32:8080 trên cùng mạng. Có thể tạo shortcut đến trang này.
- Điện thoại Android 6.0 trở lên: sideload APK Andy_SmartHome_Android.apk (bản thử ký riêng, không phải Google Play; bản sau có thể cần gỡ bản trước nếu khóa ký thay đổi). Chỉ cấp quyền cài cho ứng dụng quản lý file tin cậy trong lúc cài. APK bọc giao diện ESP32 bằng WebView, không nhúng IP cố định hoặc mã truy cập. Nhập IPv4 riêng của ESP32 (10.x, 172.16–31.x hoặc 192.168.x), port 8080 tự thêm; sau đó nhập mã Serial Monitor. Chỉ dùng Wi-Fi nội bộ tin cậy, HTTP không mã hóa, không mở port Internet. Mã đổi mỗi boot. App không có dịch vụ cloud mới, không có cảnh báo nền/notification khi đóng app; còi vật lý do ESP32 điều khiển. Giọng nói vẫn gọi Hi Andy trên ESP32. Không phải APK dành cho Windows hay iOS.
- Source Android trong apps/andy-android; workflow có hai job build firmware và APK ký thử, kiểm tra APK bằng apksigner. Giữ cấu hình v2 SG90 và Wi-Fi như cũ. 


## V2 — ghép nối, đồng bộ và đổi Wi-Fi

- Dùng cả firmware V2 và app V2; không đổi GPIO. Tất cả giới hạn tải và bơm thử được giữ nguyên; chỉ mô hình DC điện áp thấp có người giám sát, không phải hệ thống chữa cháy thật. Quyền relay/servo vẫn cần kiểm tra và cấp quyền sau khởi động.
- ESP32 là nguồn dữ liệu chung; các trang cập nhật mỗi giây qua LAN. Không dùng Firebase/cloud hay điều khiển qua Internet.
- Serial log 115200 có dòng Local pairing key (persistent, private); mã ngẫu nhiên 32 ký tự HEX được lưu NVS. Chỉ lưu trên thiết bị cá nhân, không chia sẻ. HTTP không mã hóa: chỉ dùng Wi-Fi nội bộ tin cậy, không mở cổng Internet. Mã có thể đổi nếu xóa flash, nạp lại binary hoặc bấm Đổi mã ghép nối; đọc mã mới ở Serial Monitor.
- PC: dùng địa chỉ .local in trên Serial Monitor, chọn Ghi nhớ mã. Nếu mạng chặn mDNS, IP in Serial là phương án dự phòng. Lưu mã theo origin của browser nên nếu dùng IP thay đổi thì cần ghép lại.
- Android: gỡ bản cũ nếu chữ ký khác; dùng Tìm Andy hoặc nhập IP, xác nhận ID; Ghép nối bằng mã một lần. Mã mã hóa bởi Android Keystore; giữ nút Ghép nối để quên mã. Mở lại app tự kiểm tra IP cũ rồi tìm mDNS; nếu mạng chặn mDNS thì dùng IP. Mic vẫn xác nhận trước khi gửi lệnh.
- Đổi Wi-Fi: ngắt tải, bấm Đổi Wi-Fi trên Web/App, chọn bật cấu hình trên Andy. ESP32 gửi tín hiệu tắt tải rồi chuyển AP cấu hình XiaoZhi; kết nối điện thoại/PC vào Wi-Fi Xiaozhi, mở 192.168.4.1 trong app hoặc browser. Nhập Wi-Fi 2,4 GHz mới trong portal gốc rồi kết nối điện thoại/PC cùng mạng mới, Tìm lại Andy. Nếu mạng cũ mạnh hơn, tắt mạng cũ tạm. Nếu offline, giữ BOOT lúc máy đã khởi động (không giữ khi bật nguồn) để vào cấu hình, hoặc khởi động lại và dùng provisioning gốc. Không thay đổi Wi-Fi khi tải đang hoạt động. Chỉ cấu hình tại chỗ.
