#pragma once
#include <windows.h>
#include <cstdint>
#include <optional>
#include <string>

namespace ff {

// 自定义消息
enum : UINT {
    WM_APP_RESULTS = WM_APP + 1,       // wParam = 搜索代号
    WM_APP_INDEX_PROGRESS,             // wParam = 已发现对象数
    WM_APP_INDEX_DONE,
    WM_APP_TRAY,                       // 托盘回调
    WM_APP_TOGGLE,                     // 热键/双击 Ctrl/第二实例 -> 显示或隐藏
    WM_APP_SHOW,
    WM_APP_SORT,
    WM_APP_ICONS,                      // 后台真实图标已就绪                       // 列头点击改变排序                       // 第二实例 -> 仅显示
    WM_APP_SELECTION_CHANGED,
    WM_APP_FILE_ATTRIBUTES,
};

constexpr const wchar_t* kMainClass = L"FlashFind.MainWindow";
constexpr const wchar_t* kAppName = L"闪寻 FlashFind";
constexpr ULONG_PTR kSearchCommandCopyData = 0x46465343;  // FFSC
constexpr size_t kMaxCommandLineChars = 32767;

enum class SortCol : uint8_t;
struct LaunchOptions {
    std::optional<std::wstring> search;
    std::wstring select;
    int filter = -1;
    std::optional<SortCol> sortColumn;
    std::optional<bool> sortDescending;
    bool pathSearch = false;
    bool reindex = false;
    bool hidden = false;
    bool help = false;
    bool quit = false;

    bool HasSearchOptions() const {
        return search.has_value() || !select.empty() || filter >= 0 || sortColumn.has_value() || sortDescending.has_value();
    }
};

LaunchOptions ParseLaunchOptions(const wchar_t* commandLine);

class App {
public:
    int Run(HINSTANCE inst, int show);
    static HINSTANCE Instance();
};

} // namespace ff
