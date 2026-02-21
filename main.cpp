#include <iostream>
#include <vector>
#include <string>
#include <filesystem>
#include <windows.h>
#include <thread>
#include <mutex>
#include <queue>
#include <condition_variable>
#include <atomic>
#include <algorithm>
#include <functional>
#include <chrono>

namespace fs = std::filesystem;

const std::wstring TARGET_DIR_RAW = L"D:\\winflag\\";
std::wstring GLOBAL_TARGET_PATH;
std::atomic<long> g_copy_success{0};
std::atomic<long> g_copy_failed{0};
std::atomic<long> g_scan_errors{0};

class ThreadPool {
public:
    ThreadPool(size_t threads) : stop(false) {
        threads = (std::max)((size_t)1, threads);
        for(size_t i = 0; i < threads; ++i)
            workers.emplace_back([this] {
                for(;;) {
                    std::function<void()> task;
                    {
                        std::unique_lock<std::mutex> lock(this->queue_mutex);
                        this->condition.wait(lock, [this]{ return this->stop || !this->tasks.empty(); });
                        if(this->stop && this->tasks.empty()) return;
                        task = std::move(this->tasks.front());
                        this->tasks.pop();
                    }
                    task();
                }
            });
    }
    template<class F> void enqueue(F&& f) {
        {
            std::unique_lock<std::mutex> lock(queue_mutex);
            tasks.emplace(std::forward<F>(f));
        }
        condition.notify_one();
    }
    ~ThreadPool() {
        { std::unique_lock<std::mutex> lock(queue_mutex); stop = true; }
        condition.notify_all();
        for(std::thread &worker: workers) worker.join();
    }
private:
    std::vector<std::thread> workers;
    std::queue<std::function<void()>> tasks;
    std::mutex queue_mutex;
    std::condition_variable condition;
    bool stop;
};

std::wstring normalize_path(const std::wstring& path) {
    wchar_t buffer[MAX_PATH * 2];
    GetFullPathNameW(path.c_str(), MAX_PATH * 2, buffer, NULL);
    std::wstring full = buffer;
    if (full.compare(0, 4, L"\\\\?\\") != 0) {
        full = L"\\\\?\\" + full;
    }
    if (full.back() != L'\\') full += L'\\';
    return full;
}

bool is_target_file(const fs::path& p) {
    if (!p.has_extension()) return false;
    std::wstring ext = p.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    return (ext == L".jpg" || ext == L".png" || ext == L".jpeg");
}

void fast_copy(const std::wstring& src_str) {
    try {
        fs::path src(src_str);
        std::wstring filename = src.filename().wstring();
        fs::path dest = fs::path(GLOBAL_TARGET_PATH) / filename;

        int counter = 1;
        while (fs::exists(dest)) {
            std::wstring new_name = src.stem().wstring() + L"_" + std::to_wstring(counter++) + src.extension().wstring();
            dest = fs::path(GLOBAL_TARGET_PATH) / new_name;
        }

        if (CopyFileW(src_str.c_str(), dest.wstring().c_str(), FALSE)) {
            g_copy_success++;
        } else {
            g_copy_failed++;
        }
    } catch (...) {
        g_copy_failed++;
    }
}

void scan_directory(std::wstring path, ThreadPool& pool) {
    if (path.size() >= GLOBAL_TARGET_PATH.size()) {
        if (path.compare(0, GLOBAL_TARGET_PATH.size(), GLOBAL_TARGET_PATH) == 0) return;
    }

    std::wstring search_path = path + (path.back() == L'\\' ? L"*" : L"\\*");
    WIN32_FIND_DATAW find_data;
    HANDLE hFind = FindFirstFileExW(search_path.c_str(), FindExInfoBasic, &find_data, FindExSearchNameMatch, NULL, 0);

    if (hFind == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_ACCESS_DENIED) g_scan_errors++;
        return;
    }

    do {
        std::wstring name = find_data.cFileName;
        if (name == L"." || name == L"..") continue;
        std::wstring full_path = path + (path.back() == L'\\' ? L"" : L"\\") + name;

        if (find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(find_data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                scan_directory(full_path, pool);
            }
        } else {
            if (is_target_file(full_path)) {
                pool.enqueue([full_path]() {
                    fast_copy(full_path);
                });
            }
        }
    } while (FindNextFileW(hFind, &find_data));

    FindClose(hFind);
}

std::vector<std::wstring> get_fixed_drives() {
    std::vector<std::wstring> drives;
    wchar_t drive_strings[256];
    if (GetLogicalDriveStringsW(254, drive_strings)) {
        wchar_t* drive = drive_strings;
        while (*drive) {
            if (GetDriveTypeW(drive) == DRIVE_FIXED) {
                drives.push_back(normalize_path(drive));
            }
            drive += lstrlenW(drive) + 1;
        }
    }
    return drives;
}

int main() {
    std::ios::sync_with_stdio(false);
    
    try {
        if (!fs::exists(TARGET_DIR_RAW)) {
            fs::create_directories(TARGET_DIR_RAW);
        }
    } catch (...) {}
    GLOBAL_TARGET_PATH = normalize_path(TARGET_DIR_RAW);

    std::wcout << L"Target Directory: " << GLOBAL_TARGET_PATH << std::endl;

    size_t num_threads = (std::max)(1u, std::thread::hardware_concurrency()) * 2;
    
    auto start_time = std::chrono::high_resolution_clock::now();

    {
        ThreadPool pool(num_threads);
        auto drives = get_fixed_drives();
        std::vector<std::thread> scanners;

        std::cout << "Scanning drives: ";
        for (const auto& d : drives) std::wcout << d << " ";
        std::cout << std::endl;

        for (const auto& drive : drives) {
            scanners.emplace_back([drive, &pool]() {
                scan_directory(drive, pool);
            });
        }

        for (auto& t : scanners) {
            if (t.joinable()) t.join();
        }
        
        std::cout << "Scan enumeration complete. Finishing copy tasks..." << std::endl;
    }

    auto end_time = std::chrono::high_resolution_clock::now();
    std::chrono::duration<double> elapsed = end_time - start_time;

    std::cout << "\n--- Final Report ---" << std::endl;
    std::cout << "Time elapsed    : " << elapsed.count() << "s" << std::endl;
    std::cout << "Files copied    : " << g_copy_success.load() << std::endl;
    std::cout << "Copy failures   : " << g_copy_failed.load() << std::endl;
    std::cout << "Scan/Access errs: " << g_scan_errors.load() << std::endl;
    std::cout << "Process finished." << std::endl;

    return 0;
}
