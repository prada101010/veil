#include "platform/input.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "imgui_internal.h"

namespace esp {

bool isPointOnMenu(float x, float y);

namespace {

std::atomic<int> s_display_width{0};
std::atomic<int> s_display_height{0};
std::atomic<int> s_display_rotation{0};

constexpr uint16_t VIRTUAL_BUSTYPE = BUS_I2C;
constexpr uint16_t VIRTUAL_VENDOR = 0x1209;
constexpr uint16_t VIRTUAL_PRODUCT = 0x0002;
constexpr uint16_t VIRTUAL_VERSION = 0x0100;

bool isVirtualTouch(int fd) {
    input_id id{};
    if (ioctl(fd, EVIOCGID, &id) != 0) {
        return false;
    }
    return id.bustype == VIRTUAL_BUSTYPE && id.vendor == VIRTUAL_VENDOR &&
           id.product == VIRTUAL_PRODUCT && id.version == VIRTUAL_VERSION;
}

struct HitRect {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
};

struct QueuedInput {
    bool button = false;
    float x = 0.0f;
    float y = 0.0f;
    bool down = false;
};

struct TouchSlot {
    bool down = false;
    int tracking_id = -1;
    float raw_x = 0.0f;
    float raw_y = 0.0f;
};

struct InputDevice {
    int fd = -1;
    bool mt_b = false;
    bool grabbed = false;
    int uinput_fd = -1;
    int abs_min_x = 0;
    int abs_max_x = 0;
    int abs_min_y = 0;
    int abs_max_y = 0;
    int current_slot = 0;
    bool gesture_active = false;
    bool gesture_blocked = false;
    bool last_button = false;
    float last_x = 0.0f;
    float last_y = 0.0f;
    std::array<TouchSlot, 10> slots{};
    std::vector<input_event> batch;
};

std::mutex s_queue_mutex;
std::vector<QueuedInput> s_queue;
std::mutex s_hit_mutex;
std::vector<HitRect> s_hit_rects;
std::atomic<bool> s_input_running{false};
std::thread s_input_thread;
std::vector<InputDevice> s_devices;

void push(const QueuedInput &event) {
    std::lock_guard<std::mutex> lock(s_queue_mutex);
    if (s_queue.size() > 4096) {
        s_queue.erase(s_queue.begin(), s_queue.begin() + 1024);
    }
    s_queue.push_back(event);
}

bool hasAbs(int fd, int code) {
    uint8_t bits[(ABS_CNT + 7) / 8] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(bits)), bits) < 0) {
        return false;
    }
    return (bits[code / 8] >> (code % 8)) & 1;
}

bool hasKey(int fd, int code) {
    uint8_t bits[(KEY_CNT + 7) / 8] = {0};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bits)), bits) < 0) {
        return false;
    }
    return (bits[code / 8] >> (code % 8)) & 1;
}

int normalizeRotation(int value) {
    return ((value % 360) + 360) % 360;
}

int touchRotation() {
    int rotation = s_display_rotation.load();
    if (rotation > 3 && rotation % 90 == 0) {
        return normalizeRotation(rotation);
    }
    if (rotation >= 0 && rotation <= 3) {
        return normalizeRotation(rotation * 90);
    }
    return 0;
}

ImVec2 mapTouch(const InputDevice &device, float raw_x, float raw_y) {
    float width = static_cast<float>(std::max(1, device.abs_max_x - device.abs_min_x));
    float height = static_cast<float>(std::max(1, device.abs_max_y - device.abs_min_y));
    float nx = std::clamp((raw_x - device.abs_min_x) / width, 0.0f, 1.0f);
    float ny = std::clamp((raw_y - device.abs_min_y) / height, 0.0f, 1.0f);

    int rotation = touchRotation();
    if (rotation == 0) {
        const bool raw_landscape = (device.abs_max_x - device.abs_min_x) >
                                   (device.abs_max_y - device.abs_min_y);
        const bool screen_landscape =
            s_display_width.load() > s_display_height.load();
        if (raw_landscape != screen_landscape) {
            rotation = screen_landscape ? 90 : 270;
        }
    }
    rotation = normalizeRotation(rotation);

    switch (rotation) {
        case 90:
            std::swap(nx, ny);
            ny = 1.0f - ny;
            break;
        case 180:
            nx = 1.0f - nx;
            ny = 1.0f - ny;
            break;
        case 270:
            std::swap(nx, ny);
            nx = 1.0f - nx;
            break;
        default:
            break;
    }

    return ImVec2(nx * static_cast<float>(std::max(1, s_display_width.load())),
                  ny * static_cast<float>(std::max(1, s_display_height.load())));
}

int createVirtualTouch(const InputDevice &device) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        std::fprintf(stderr, "[veil] buka /dev/uinput gagal: %s\n", std::strerror(errno));
        return -1;
    }

    ioctl(fd, UI_SET_EVBIT, EV_SYN);
    ioctl(fd, UI_SET_EVBIT, EV_ABS);
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_ABSBIT, ABS_X);
    ioctl(fd, UI_SET_ABSBIT, ABS_Y);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_POSITION_X);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_POSITION_Y);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_SLOT);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_TRACKING_ID);
    ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH);
    ioctl(fd, UI_SET_KEYBIT, BTN_TOOL_FINGER);
    ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);

    uinput_user_dev user_device{};
    std::snprintf(user_device.name, UINPUT_MAX_NAME_SIZE, "NVTCapacitiveTouchScreen");
    user_device.id.bustype = VIRTUAL_BUSTYPE;
    user_device.id.vendor = VIRTUAL_VENDOR;
    user_device.id.product = VIRTUAL_PRODUCT;
    user_device.id.version = VIRTUAL_VERSION;
    user_device.absmin[ABS_X] = device.abs_min_x;
    user_device.absmax[ABS_X] = device.abs_max_x;
    user_device.absmin[ABS_Y] = device.abs_min_y;
    user_device.absmax[ABS_Y] = device.abs_max_y;
    user_device.absmin[ABS_MT_POSITION_X] = device.abs_min_x;
    user_device.absmax[ABS_MT_POSITION_X] = device.abs_max_x;
    user_device.absmin[ABS_MT_POSITION_Y] = device.abs_min_y;
    user_device.absmax[ABS_MT_POSITION_Y] = device.abs_max_y;
    user_device.absmin[ABS_MT_SLOT] = 0;
    user_device.absmax[ABS_MT_SLOT] = 9;
    user_device.absmin[ABS_MT_TRACKING_ID] = 0;
    user_device.absmax[ABS_MT_TRACKING_ID] = 65535;

    if (write(fd, &user_device, sizeof(user_device)) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        std::fprintf(stderr, "[veil] buat uinput touch gagal: %s\n", std::strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

void openDevices() {
    DIR *dir = opendir("/dev/input");
    if (!dir) {
        std::fprintf(stderr, "[veil] tidak bisa buka /dev/input\n");
        return;
    }

    dirent *entry = nullptr;
    while ((entry = readdir(dir)) != nullptr) {
        if (std::strncmp(entry->d_name, "event", 5) != 0) {
            continue;
        }
        std::string path = std::string("/dev/input/") + entry->d_name;
        int fd = open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        }
        if (fd < 0) {
            continue;
        }

        char name[128] = {0};
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        if (isVirtualTouch(fd) || std::strstr(name, "android-native-imgui")) {
            close(fd);
            continue;
        }

        InputDevice device;
        device.fd = fd;
        const bool is_touch = hasAbs(fd, ABS_MT_POSITION_X) && hasAbs(fd, ABS_MT_POSITION_Y);
        if (!is_touch) {
            close(fd);
            continue;
        }
        device.mt_b = hasAbs(fd, ABS_MT_SLOT);

        input_absinfo abs_x{};
        input_absinfo abs_y{};
        ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &abs_x);
        ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &abs_y);
        if (abs_x.maximum <= abs_x.minimum || abs_y.maximum <= abs_y.minimum) {
            ioctl(fd, EVIOCGABS(ABS_X), &abs_x);
            ioctl(fd, EVIOCGABS(ABS_Y), &abs_y);
        }
        device.abs_min_x = abs_x.minimum;
        device.abs_max_x = abs_x.maximum;
        device.abs_min_y = abs_y.minimum;
        device.abs_max_y = abs_y.maximum;
        if (device.abs_max_x <= 0 || device.abs_max_y <= 0) {
            close(fd);
            continue;
        }

        device.uinput_fd = createVirtualTouch(device);
        if (device.uinput_fd >= 0 && ioctl(fd, EVIOCGRAB, 1) == 0) {
            device.grabbed = true;
        } else if (device.uinput_fd >= 0) {
            std::fprintf(stderr, "[veil] EVIOCGRAB gagal di %s: %s\n", path.c_str(),
                         std::strerror(errno));
            close(device.uinput_fd);
            device.uinput_fd = -1;
        }
        std::fprintf(stderr,
                     "[veil] %s touch(%s) mt_b=%d range=%d..%d,%d..%d grab=%d uinput=%d\n",
                     path.c_str(), name, device.mt_b ? 1 : 0, device.abs_min_x,
                     device.abs_max_x, device.abs_min_y, device.abs_max_y,
                     device.grabbed ? 1 : 0, device.uinput_fd);
        s_devices.push_back(std::move(device));
    }
    closedir(dir);
}

void reportTouch(InputDevice &device) {
    bool any_down = false;
    int primary = -1;
    for (int i = 0; i < static_cast<int>(device.slots.size()); ++i) {
        if (device.slots[i].down) {
            any_down = true;
            if (primary < 0) {
                primary = i;
            }
        }
    }

    if (!device.gesture_active && any_down) {
        device.gesture_active = true;
        device.gesture_blocked = false;
        if (primary >= 0) {
            const TouchSlot &slot = device.slots[primary];
            ImVec2 point = mapTouch(device, slot.raw_x, slot.raw_y);
            if (isPointOnMenu(point.x, point.y)) {
                device.gesture_blocked = true;
            }
        }
    }

    if (primary >= 0) {
        TouchSlot &slot = device.slots[primary];
        ImVec2 point = mapTouch(device, slot.raw_x, slot.raw_y);
        device.last_x = point.x;
        device.last_y = point.y;

        push(QueuedInput{false, point.x, point.y, false});
        if (!device.last_button) {
            push(QueuedInput{true, point.x, point.y, true});
            device.last_button = true;
        }
    } else if (device.last_button) {
        push(QueuedInput{true, device.last_x, device.last_y, false});
        device.last_button = false;
    }

    if (device.uinput_fd >= 0 && !device.gesture_blocked && !device.batch.empty()) {
        ssize_t unused = write(device.uinput_fd, device.batch.data(),
                               device.batch.size() * sizeof(input_event));
        (void)unused;
    }
    device.batch.clear();

    if (device.gesture_active && !any_down) {
        device.gesture_active = false;
        device.gesture_blocked = false;
    }
}

void handleTouchEvent(InputDevice &device, const input_event &event) {
    device.batch.push_back(event);

    if (event.type == EV_ABS) {
        if (event.code == ABS_MT_SLOT) {
            if (event.value >= 0 && event.value < static_cast<int>(device.slots.size())) {
                device.current_slot = event.value;
            }
            return;
        }
        TouchSlot *slot = nullptr;
        if (event.code == ABS_MT_TRACKING_ID) {
            if (device.current_slot < 0 ||
                device.current_slot >= static_cast<int>(device.slots.size())) {
                return;
            }
            slot = &device.slots[device.current_slot];
        } else if (event.code == ABS_MT_POSITION_X || event.code == ABS_MT_POSITION_Y) {
            if (device.mt_b) {
                if (device.current_slot < 0 ||
                    device.current_slot >= static_cast<int>(device.slots.size())) {
                    return;
                }
                slot = &device.slots[device.current_slot];
            } else {
                slot = &device.slots[0];
            }
        } else if (event.code == ABS_X || event.code == ABS_Y) {
            if (device.mt_b) {
                return;
            }
            slot = &device.slots[0];
        }
        if (!slot) {
            return;
        }

        if (event.code == ABS_MT_TRACKING_ID) {
            slot->tracking_id = event.value;
            slot->down = event.value != -1;
        } else if (event.code == ABS_MT_POSITION_X || event.code == ABS_X) {
            slot->raw_x = static_cast<float>(event.value);
        } else if (event.code == ABS_MT_POSITION_Y || event.code == ABS_Y) {
            slot->raw_y = static_cast<float>(event.value);
        }
    } else if (event.type == EV_KEY && event.code == BTN_TOUCH) {
        if (!device.mt_b) {
            device.slots[0].down = event.value != 0;
        }
        if (event.value == 0) {
            for (auto &slot : device.slots) {
                slot.down = false;
            }
        }
    } else if (event.type == EV_SYN && event.code == SYN_REPORT) {
        reportTouch(device);
    }
}

void inputLoop() {
    std::vector<pollfd> fds;
    while (s_input_running.load()) {
        fds.clear();
        for (auto &device : s_devices) {
            fds.push_back({device.fd, POLLIN, 0});
        }
        if (fds.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }

        int ready = poll(fds.data(), fds.size(), 50);
        if (ready <= 0) {
            continue;
        }

        for (size_t i = 0; i < s_devices.size(); ++i) {
            if (!(fds[i].revents & POLLIN)) {
                continue;
            }
            input_event events[64];
            ssize_t count = read(s_devices[i].fd, events, sizeof(events));
            if (count <= 0) {
                continue;
            }
            size_t total = static_cast<size_t>(count) / sizeof(input_event);
            for (size_t j = 0; j < total; ++j) {
                handleTouchEvent(s_devices[i], events[j]);
            }
        }
    }
}

} // namespace

void input_set_display(int width, int height, int rotation) {
    s_display_width.store(width);
    s_display_height.store(height);
    s_display_rotation.store(rotation);
}

void input_init() {
    if (s_input_running.exchange(true)) {
        return;
    }
    openDevices();
    if (s_devices.empty()) {
        std::fprintf(stderr, "[veil] tidak ada perangkat touch; jalankan sebagai root\n");
        s_input_running.store(false);
        return;
    }
    std::fprintf(stderr, "[veil] input devices: %zu\n", s_devices.size());
    s_input_thread = std::thread(inputLoop);
}

void input_shutdown() {
    if (!s_input_running.exchange(false)) {
        return;
    }
    if (s_input_thread.joinable()) {
        s_input_thread.join();
    }
    for (auto &device : s_devices) {
        if (device.uinput_fd >= 0) {
            ioctl(device.uinput_fd, UI_DEV_DESTROY);
            close(device.uinput_fd);
        }
        if (device.grabbed) {
            ioctl(device.fd, EVIOCGRAB, 0);
        }
        close(device.fd);
    }
    s_devices.clear();
}

void input_drain(ImGuiIO &io) {
    static std::vector<QueuedInput> carry;
    std::vector<QueuedInput> events;
    {
        std::lock_guard<std::mutex> lock(s_queue_mutex);
        events.swap(s_queue);
    }
    if (!carry.empty()) {
        events.insert(events.begin(), carry.begin(), carry.end());
        carry.clear();
    }

    bool pressed = false;
    for (const auto &event : events) {
        if (event.button) {
            if (event.down) {
                pressed = true;
            } else if (pressed) {
                carry.push_back(event);
                continue;
            }
            io.AddMouseButtonEvent(0, event.down);
        } else {
            io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
            io.AddMousePosEvent(event.x, event.y);
        }
    }
}

void update_hit_rects() {
    std::vector<HitRect> rects;
    ImGuiContext *context = ImGui::GetCurrentContext();
    if (context) {
        float padding = ImGui::GetStyle().WindowBorderHoverPadding;
        for (int i = 0; i < context->Windows.Size; ++i) {
            ImGuiWindow *window = context->Windows[i];
            if (!window || !window->Active || window->Hidden || window->IsFallbackWindow) {
                continue;
            }
            if (window->Flags & (ImGuiWindowFlags_NoMouseInputs | ImGuiWindowFlags_NoInputs)) {
                continue;
            }
            ImRect rect = window->Rect();
            HitRect item;
            item.x0 = rect.Min.x - padding;
            item.y0 = rect.Min.y - padding;
            item.x1 = rect.Max.x + padding;
            item.y1 = rect.Max.y + padding;
            rects.push_back(item);
        }
    }

    std::lock_guard<std::mutex> lock(s_hit_mutex);
    s_hit_rects.swap(rects);
}

bool isPointOnMenu(float x, float y) {
    std::lock_guard<std::mutex> lock(s_hit_mutex);
    for (const auto &rect : s_hit_rects) {
        if (x >= rect.x0 && x <= rect.x1 && y >= rect.y0 && y <= rect.y1) {
            return true;
        }
    }
    return false;
}

} // namespace esp
