Lỗi xảy ra vì cấu hình dự án của bạn được đặt để biên dịch cho chip có `4MB` Flash, nhưng bảng phân vùng chúng ta đã tạo lại dành cho chip `16MB`.

Tôi đã cập nhật file `sdkconfig.defaults` để thay đổi cấu hình flash mặc định của dự án thành **16MB**.

Vui lòng **xóa thư mục `build`** của bạn và sau đó thử biên dịch lại từ đầu. Việc xóa thư mục `build` đảm bảo rằng cấu hình mới sẽ được áp dụng hoàn toàn.