# Mô phỏng Phần cứng Smart Locker CampusHub (2 Ngăn - Wokwi)

Dự án mô phỏng độc lập phần cứng điều khiển tủ đồ thông minh **2 pha** của CampusHub (chưa kết nối Backend), kết hợp **cả cân trọng lượng (HX711)** và **cảm biến siêu âm (HC-SR04)** ở mỗi ngăn.

## 1. Cách đưa lên Wokwi chạy ngay
1. Mở [wokwi.com](https://wokwi.com) → chọn **New Project** → **ESP32**.
2. Copy nội dung từng file trong thư mục này dán đè vào các tab tương ứng trên Wokwi:
   * `sketch.ino` → tab `sketch.ino`
   * `diagram.json` → tab `diagram.json`
   * `libraries.txt` → tab `libraries.txt` (hoặc thêm thủ công trong **Library Manager**)
3. Nhấn nút **Play (màu xanh lá)** để chạy.

> **Lưu ý khi khởi động:** Để 2 thanh trượt **HX711** ở mức `0 kg` khi bấm Play để ESP32 tự trừ bì (`tare()`) chính xác.

## 2. Dữ liệu mặc định (Mock)
* **Ngăn 1 (Trống):** Mã đơn gửi đồ = **`111111`**
* **Ngăn 2 (Đang có đồ):** Mã PIN nhận đồ = **`654321`**

## 3. Kịch bản test chuẩn 2 pha

### Kịch bản A: Gửi đồ vào Ngăn 1 (Đạt cả 2 cảm biến)
1. Bấm phím **`A`** (Gửi đồ) → nhập **`111111`** → bấm **`#`**.
2. **Pha 1:** Servo Ngăn 1 quay `90°` (Mở chốt).
3. Click vào **Slide Switch Ngăn 1** (`sw1`) gạt sang trái (`3V3`) để mô phỏng **Mở cửa**.
4. Chỉnh cảm biến Ngăn 1 để giả lập bỏ đồ vào:
   * Click **HX711 Ngăn 1** (`hx1`) → kéo trọng lượng lên ví dụ **`1.2 kg`** (ngưỡng `>= 0.05 kg`).
   * Click **HC-SR04 Ngăn 1** (`sr1`) → kéo khoảng cách xuống ví dụ **`10 cm`** (ngưỡng `<= 20 cm`).
5. Gạt **Slide Switch Ngăn 1** (`sw1`) về phải (`GND`) để mô phỏng **Đóng cửa**.
6. **Pha 2:** Cả 2 cảm biến đều đạt → Servo quay về `0°` (Khóa), LCD hiển thị **PIN nhận đồ mới** vừa được sinh ra (ví dụ để bạn test nhận lại đồ ở Ngăn 1!).

*(Thử nghiệm báo lỗi: Nếu bạn gạt đóng cửa khi chưa kéo HX711 hoặc HC-SR04 chưa `<= 20 cm`, còi Buzzer sẽ báo lỗi và từ chối chốt đơn).*

### Kịch bản B: Nhận đồ từ Ngăn 2
1. Trước khi đóng cửa, hãy giả lập Ngăn 2 đang có đồ sẵn: kéo **`hx2`** lên `> 0.05 kg` và **`sr2`** xuống `< 20 cm`.
2. Bấm phím **`B`** (Nhận đồ) → nhập **`654321`** → bấm **`#`** → Servo Ngăn 2 mở chốt (`90°`).
3. Gạt **`sw2`** sang **Mở cửa**, kéo **`hx2`** về **`0 kg`** và **`sr2`** ra **`> 20 cm`** (lấy hết đồ ra).
4. Gạt **`sw2`** về **Đóng cửa** → Cả 2 cảm biến xác nhận ngăn trống → Khóa chốt và hoàn tất!
