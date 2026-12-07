# SmartCart – Giỏ hàng thông minh

## Cấu trúc

- `cart/` chứa firmware PlatformIO cho ESP32 DevKit V1 trên giỏ, gồm RFID RC522, HX711, TFT ILI9341, nút thanh toán và BLE.
- `station/` chứa firmware PlatformIO cho trạm BLE XIAO ESP32-S3.
- `web/` chứa máy chủ Node.js, giao diện giám sát và bộ kiểm thử backend.

## Chạy dự án

1. Sao chép `web/config.example.json` thành `web/config.local.json`. Chọn các khóa riêng và đặt cùng khóa cho mỗi thiết bị tương ứng trong cấu hình firmware.
2. Trong thư mục `web`, chạy `npm ci` rồi `npm start`. Mở `http://localhost:3000`. Chạy `npm test` để kiểm tra backend.
3. Điền Wi-Fi và IPv4 của máy chủ vào `cart/include/config.h` và `station/src/config.h`. Điền cấu hình ngân hàng của giỏ nếu thử tạo VietQR. Cấp nguồn cho từng board rồi mở từng thư mục firmware trong PlatformIO để nạp.
4. Dùng `TARE` khi khay trống, sau đó dùng `RAW` với một tải có khối lượng đã biết để hiệu chuẩn. Cập nhật hệ số và khối lượng sản phẩm trước khi thử đối chiếu cân.

Cấu hình cân trong bản này là ảnh chụp cấu hình thử nghiệm tại thời điểm đóng gói. Các chuỗi YOUR_* là giá trị mẫu. Chỉ giữ cấu hình thực trên máy; trước khi commit, kiểm tra các file cấu hình firmware không chứa mật khẩu, khóa API hoặc tài khoản ngân hàng thật.
