#pragma once
#include "App.h"
#include "Hotkey.h"
#include "Index.h"
#include "ResultList.h"
#include "Search.h"
#include "Tray.h"
#include "ImagePreview.h"
#include <memory>
#include <shlobj.h>

namespace ff {

class MainWindow {
public:
    bool Create(int show, const LaunchOptions& options);
    bool PreTranslate(MSG& msg);   // 键盘快捷键
    HWND Hwnd() const { return hwnd_; }
private:
    enum class SearchAction { None, SelectFirst, Open, OpenPath };
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT Handle(UINT, WPARAM, LPARAM);
    void OnCreate();
    void Layout();
    void UpdateFonts();
    void ApplyTheme();
    void SyncMenuFlags();
    void Paint();
    void BuildMenu();
    void StartIndex(bool force);
    void Refresh();   // F5：磁盘属性覆盖 + 增量索引
    void RunSearch(bool criteriaChanged = false);
    void ScheduleSearch();   // 输入防抖
    void RunSearchAction(SearchAction action);
    void ApplyLaunchOptions(const LaunchOptions& options);
    bool ReceiveSearchCommand(const COPYDATASTRUCT* data);
    void SelectPendingResult(const SearchResult& result);
    void UpdateStatus();
    void UpdateTitle();

    void Toggle();
    void ShowAndFocus();
    void HideToTray();

    void OpenItems(bool openPath, bool useFirstIfNone = false);
    void CopyPaths(bool nameOnly);
    void ShowProperties();
    bool ShowImagePreview();
    void HideImagePreview();
    void ContextMenu(POINT screenPt);
    void TrayMenu();
    void ServiceAction(bool install);
    void SavePlacement();
    std::vector<std::wstring> SelectedPaths() const;
    void Rename();
    void BeginInlineRename();
    void EndInlineRename(bool commit);
    static LRESULT CALLBACK RenameEditProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    void Delete(bool permanent);
    void ClipboardFiles(bool cut);
    void PasteFiles();
    void CopyOrMoveTo(bool move);
    void InstallUrlProtocol(bool install);
    void InstallFolderContextMenu(bool install);
    void HistoryUpDown(int delta);   // 搜索框 ↑/↓ 浏览历史
    bool DarkMenuBar(UINT m, WPARAM w, LPARAM l, LRESULT* out);

    HWND hwnd_ = nullptr, edit_ = nullptr, svcBtn_ = nullptr, filter_ = nullptr;
    HBITMAP shieldBmp_ = nullptr;
    HWND renameEdit_ = nullptr; std::wstring renamePath_, renameOrig_; bool renameEnding_ = false;
    std::vector<std::wstring> historyCache_; int historyPos_ = -1; std::wstring historyDraft_;
    std::wstring pendingSelect_;
    IContextMenu2* cm2_ = nullptr;
    IContextMenu3* cm3_ = nullptr;
    int svcBtnW_ = 0;
    ResultList list_;
    Indexer indexer_;
    std::unique_ptr<Searcher> searcher_;
    uint64_t requestedSearch_ = 0;
    SearchAction pendingSearchAction_ = SearchAction::None;
    Tray tray_;
    bool noteShown_ = false;
    bool refreshAttrsOnResults_ = false;
    bool selectionStatusPending_ = false;
    HotkeyManager hotkeys_;
    bool hotkeyFailed_ = false;
    HFONT font_ = nullptr, bold_ = nullptr;
    RECT searchRc_{}, statusRc_{};
    std::wstring statusLeft_;
    double lastSearchMs_ = 0;
    UINT taskbarCreated_ = 0;
    HICON iconBig_ = nullptr, iconSmall_ = nullptr;
    ImagePreview imagePreview_;
    bool spacePreviewHeld_ = false;
    static constexpr UINT_PTR kSearchTimerId = 42;
    static constexpr UINT kSearchDebounceMs = 50;
};

} // namespace ff
