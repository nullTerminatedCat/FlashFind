#include "OptimizationTests.h"
#include "../src/App.h"
#include "../src/Db.h"
#include "../src/Index.h"
#include "../src/Usn.h"
#include "../src/Search.h"
#include "../src/Fold.h"
#include "../src/ResultList.h"
#include <winioctl.h>
#include <cstdio>
#include <chrono>

namespace ff {
namespace {
struct Checks {
    int failed = 0;
    void operator()(bool ok, const char* label) {
        printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
        if (!ok) ++failed;
    }
};

uint32_t Add(VolumeData& v, const wchar_t* name, uint32_t parent, bool dir, uint64_t frn) {
    auto id = v.Add(name, wcslen(name), parent, dir ? kFlagDir : 0, dir ? 0 : 123, 1000);
    v.frn.push_back(frn);
    return id;
}

std::shared_ptr<IndexData> Fixture() {
    VolumeData v; v.info.root = L"T:"; v.info.mft = v.info.ntfs = true;
    Add(v, L"T:", kNoParent, true, 1);
    Add(v, L"Report.txt", 0, false, 2);
    Add(v, L"Docs", 0, true, 3);
    std::vector<VolumeData> vols; vols.push_back(std::move(v));
    return Merge(vols, 0);
}

UsnEvent Event(uint64_t frn, uint64_t parent, uint32_t reason, const wchar_t* name, bool dir = false) {
    UsnEvent e; e.frn = frn; e.parent = parent; e.reason = reason;
    e.attrs = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_ARCHIVE;
    e.time = 9000; e.name = name;
    return e;
}

void MetadataTests(Checks& check) {
    auto base = Fixture();
    LiveUpdater u(base);
    auto ev = Event(2, 1, USN_REASON_BASIC_INFO_CHANGE | USN_REASON_CLOSE, L"Report.txt");
    size_t calls = 0;
    auto lookup = [&](uint32_t vol, const std::vector<uint64_t>& frns, std::vector<LookupResult>& out) {
        ++calls;
        check(vol == 0 && frns == std::vector<uint64_t>{2}, "metadata lookup batches/deduplicates FRNs");
        out = {{1, 1, 456, 2000}};
    };
    u.Apply(0, {ev, ev}, lookup);
    auto snap = u.Commit();
    check(calls == 1 && snap && snap->entries[1].size == 456 && snap->entries[1].mtime == 2000,
          "standalone BASIC_INFO_CHANGE publishes fresh metadata");
    check(base->entries[1].size == 123 && base->entries[1].mtime == 1000,
          "previous snapshot remains immutable");
    if (snap) {
        check(snap->byName == base->byName, "metadata-only update preserves name order");
        u.Apply(0, {ev}, lookup);
        check(!u.Dirty() && !u.Commit(), "unchanged metadata does not publish/save a snapshot");
        ev.reason = USN_REASON_DATA_EXTEND | USN_REASON_CLOSE;
        u.Apply(0, {ev}, lookup);
        check(!u.Dirty(), "unchanged data event does not publish/save a snapshot");
        u.Apply(0, {ev}, [](uint32_t, const auto&, auto& out) { out = {{}}; });
        check(!u.Dirty(), "failed lookup preserves known size/time, not the USN event time");
        u.Apply(0, {ev}, [](uint32_t, const auto&, auto& out) { out = {{1, 0, 789, 0}}; });
        auto partial = u.Commit();
        check(partial && partial->entries[1].size == 789 && partial->entries[1].mtime == 2000,
              "partial lookup updates size while preserving known modification time");
    }
    LiveUpdater deleted(base);
    deleted.Apply(0, {ev, Event(2, 1, USN_REASON_FILE_DELETE, L"Report.txt")},
        [&](uint32_t, const auto&, auto&) { check(false, "deleted file must not be looked up"); });
    auto gone = deleted.Commit();
    check(gone && gone->entries[1].IsDeleted(), "delete supersedes queued metadata lookup");
}

void MovedInTests(Checks& check) {
    auto base = Fixture();
    LiveUpdater u(base);
    u.SetFilter(0, {L"T:\\Inbox\\Keep\\Skip"}, {L"T:\\Inbox\\Keep"});
    u.SetScanner([&](uint32_t, const std::wstring& path, VolumeData& out) {
        check(path == L"T:\\Inbox", "moved directory is scanned at its new path");
        Add(out, L"Inbox", kNoParent, true, 10);
        Add(out, L"Keep", 0, true, 11);
        Add(out, L"yes.txt", 1, false, 12);
        Add(out, L"Other", 0, true, 13);
        Add(out, L"no.txt", 3, false, 14);
        Add(out, L"Skip", 1, true, 15);
        Add(out, L"excluded.txt", 5, false, 16);
        Add(out, L"outside.txt", 0, false, 17);
        return true;
    });
    u.Apply(0, {Event(10, 1, USN_REASON_RENAME_NEW_NAME, L"Inbox", true)}, {});
    auto snap = u.Commit();
    check(snap && u.Find(0, 10) != SIZE_MAX && u.Find(0, 11) != SIZE_MAX && u.Find(0, 12) != SIZE_MAX,
          "moved-in scan keeps include-only ancestors and selected subtree");
    check(u.Find(0, 13) == SIZE_MAX && u.Find(0, 14) == SIZE_MAX && u.Find(0, 17) == SIZE_MAX,
          "moved-in scan rejects include-only siblings and their descendants");
    check(u.Find(0, 15) != SIZE_MAX && u.Find(0, 16) == SIZE_MAX,
          "moved-in scan keeps excluded directory itself but rejects its contents");
}

void GlobTests(Checks& check) {
    auto base = Fixture();
    for (bool fast : {false, true}) {
        g_fastAscii = fast;
        MatchOpts opt; opt.matchCase = true;
        auto matches = [&](const wchar_t* pattern, size_t want) {
            auto q = CompileQuery(pattern, opt);
            std::vector<uint32_t> out;
            SearchQuery(*base, *q, out, [] { return false; });
            check(out.size() == want, "case-sensitive glob respects literals with ? and multiple *");
        };
        matches(L"R?port.txt", 1); matches(L"r?port.txt", 0);
        matches(L"R*p*t.txt", 1); matches(L"r*p*t.txt", 0);
        opt.matchCase = false;
        matches(L"r?port.txt", 1); matches(L"R*p*t.txt", 1);
    }
    g_fastAscii = true;
}

void QueryFilterTests(Checks& check) {
    const auto data = Fixture();
    auto matches = [&](const wchar_t* text, const wchar_t* filter, MatchOpts opts = {}) {
        auto query = CompileQuery(text, opts, filter);
        std::vector<uint32_t> items;
        SearchQuery(*data, *query, items, [] { return false; });
        return items;
    };
    const std::vector<uint32_t> report{1};
    check(matches(L"regex:^Report\\.txt$", L"") == report &&
          matches(L"\"Report", L"") == report && matches(L"", L"ext:txt") == report,
          "filename patterns and extension filter work individually");
    check(matches(L"regex:^Report\\.txt$", L"ext:txt") == report,
          "extension filter preserves an inline regular expression");
    check(matches(L"\"Report", L"ext:txt") == report,
          "extension filter applies while typing a quoted filename");
    check(matches(L"Report|Docs", L"ext:txt") == report,
          "extension filter applies to every OR branch");
    MatchOpts opts;
    opts.matchPath = true;
    opts.matchRegex = true;
    check(matches(L"^T:.*Report\\.txt$", L"ext:txt", opts) == report,
          "regular expression mode respects the match path option");
}

void LaunchOptionTests(Checks& check) {
    const auto folder = ParseLaunchOptions(LR"(FlashFind.exe -p "T:\Work Files\中文资料" -filter 文档)");
    check(folder.search == LR"(path:"T:\Work Files\中文资料")" && folder.pathSearch && folder.filter == 3,
          "Explorer directory paths with spaces and Unicode stay inside one search term");
    const auto root = ParseLaunchOptions(LR"(FlashFind.exe -p "T:\")");
    check(root.search == LR"(path:"T:\")", "Explorer drive root retains the trailing backslash");
    const auto select = ParseLaunchOptions(LR"(FlashFind.exe -s "" -sort name -sort-ascending -select "T:\Work Files\a.txt")");
    check(select.search && select.search->empty() && select.sortColumn == SortCol::Name &&
          select.sortDescending == false && select.select == LR"(T:\Work Files\a.txt)",
          "explicit empty search and default sort can be sent to an existing window");

    VolumeData volume;
    volume.info.root = L"T:";
    Add(volume, L"T:", kNoParent, true, 1);
    const auto work = Add(volume, L"Work Files", 0, true, 2);
    const auto documents = Add(volume, L"中文资料", work, true, 3);
    const auto target = Add(volume, L"a.txt", documents, false, 4);
    Add(volume, L"Work Files 中文资料.txt", 0, false, 5);
    std::vector<VolumeData> volumes{std::move(volume)};
    auto data = Merge(volumes, 0);
    auto query = CompileQuery(folder.search.value_or(L""), {}, L"ext:txt");
    std::vector<uint32_t> items;
    SearchQuery(*data, *query, items, [] { return false; });
    check(items == std::vector<uint32_t>{target}, "the Explorer query matches the intended directory's files");
}

LRESULT CALLBACK SelectionTestWindow(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    auto* list = reinterpret_cast<ResultList*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(l);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    } else if (msg == WM_NOTIFY) {
        LRESULT result = 0;
        if (list && list->OnNotify(reinterpret_cast<NMHDR*>(l), &result)) return result;
    } else if (msg == WM_APP_FILE_ATTRIBUTES && list) {
        list->ApplyRefreshedAttrs();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

template <class Predicate>
bool PumpUntil(Predicate ready) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (ready()) return true;
        Sleep(1);
    } while (std::chrono::steady_clock::now() < until);
    return false;
}

std::wstring MakeTempFile(Checks& check) {
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    const auto length = GetTempPathW(MAX_PATH, dir);
    const bool created = length > 0 && length < MAX_PATH && GetTempFileNameW(dir, L"ffr", 0, path) != 0;
    check(created, "refresh test creates a temporary fixture");
    return created ? path : L"";
}

void AttributeRefreshTests(Checks& check, ResultList& list) {
    const std::wstring path = MakeTempFile(check);
    if (path.empty()) return;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    DWORD written = 0;
    char bytes[42]{};
    const bool sized = file != INVALID_HANDLE_VALUE && WriteFile(file, bytes, sizeof(bytes), &written, nullptr) && written == sizeof(bytes);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    check(sized, "attribute refresh fixture has a different size on disk");
    const auto slash = path.find_last_of(L'\\');
    const auto folder = path.substr(0, slash);
    const auto name = path.substr(slash + 1);
    auto setResults = [&](bool moved) {
        VolumeData volume;
        volume.info.root = folder;
        Add(volume, folder.c_str(), kNoParent, true, 1);
        if (moved) Add(volume, L"other-file.tmp", 0, false, 3);
        const auto resultItem = Add(volume, name.c_str(), 0, false, 2);
        std::vector<uint32_t> order;
        for (int i = 0; i < 100; ++i) {
            const auto missing = L"missing-refresh-file-" + std::to_wstring(i) + L".tmp";
            order.push_back(Add(volume, missing.c_str(), 0, false, 4 + i));
        }
        order.push_back(resultItem);
        std::vector<VolumeData> volumes{std::move(volume)};
        auto result = std::make_shared<SearchResult>();
        result->data = Merge(volumes, 0);
        result->items = std::move(order);
        list.SetResults(std::move(result));
        return resultItem;
    };
    const auto original = setResults(false);
    const HWND view = list.Hwnd();
    ListView_SetItemState(view, 100, LVIS_SELECTED, LVIS_SELECTED);
    const int page = std::max(0, ListView_GetCountPerPage(view));
    list.RefreshAttrsFromDisk(page + 2);
    check(list.DisplaySize(original) == 123, "F5 defers applying disk attributes until the UI receives a batch");
    const auto remapped = setResults(true);
    check(sized && PumpUntil([&] { return list.DisplaySize(remapped) == sizeof(bytes); }) &&
          list.DisplaySize(original) == 123,
          "F5 includes an off-screen selected file and remaps the reply to the same path after reindexing");
    DeleteFileW(path.c_str());
    list.RefreshAttrsFromDisk(page + 2);
    check(PumpUntil([&] { return list.DisplaySize(remapped) == 123; }),
          "a refreshed missing file drops its previous on-disk size override");
}

void SelectionTests(Checks& check) {
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&controls);
    WNDCLASSW window{};
    window.hInstance = GetModuleHandleW(nullptr);
    window.lpfnWndProc = SelectionTestWindow;
    window.lpszClassName = L"FlashFind.SelectionTest";
    RegisterClassW(&window);
    ResultList list;
    HWND parent = CreateWindowExW(0, window.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
                                 0, 0, 500, 300, nullptr, nullptr, window.hInstance, &list);
    HWND view = parent ? list.Create(parent, 1) : nullptr;
    check(view != nullptr, "selection test creates an owner-data list view");
    if (!view) {
        if (parent) DestroyWindow(parent);
        return;
    }

    auto setResults = [&](std::shared_ptr<IndexData> data, bool descending = false) {
        auto result = std::make_shared<SearchResult>();
        result->data = std::move(data);
        result->items = result->data->byName;
        if (descending) std::reverse(result->items.begin(), result->items.end());
        list.SetResults(std::move(result));
    };
    auto selectedPaths = [&] {
        std::vector<std::wstring> paths;
        for (auto item : list.Selection()) paths.push_back(list.Results()->data->FullPath(item));
        std::sort(paths.begin(), paths.end());
        return paths;
    };

    const auto data = Fixture();
    setResults(data);
    ListView_SetItemState(view, 0, LVIS_SELECTED, LVIS_SELECTED);
    ListView_SetItemState(view, 1, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetSelectionMark(view, 0);
    const std::vector<std::wstring> selected{L"T:\\Docs", L"T:\\Report.txt"};
    check(selectedPaths() == selected, "native list state supports selecting multiple rows");
    setResults(data, true);
    check(selectedPaths() == selected, "sorting preserves the selected files");

    VolumeData volume;
    volume.info = data->volumes.front();
    Add(volume, L"T:", kNoParent, true, 1);
    Add(volume, L"Other.txt", 0, false, 4);
    const auto docs = Add(volume, L"Docs", 0, true, 3);
    Add(volume, L"Report.txt", docs, false, 5);
    Add(volume, L"Report.txt", 0, false, 2);
    std::vector<VolumeData> volumes{std::move(volume)};
    setResults(Merge(volumes, 0));
    check(selectedPaths() == selected, "reindexing preserves paths when entry numbers change and names repeat");
    const int focus = list.FocusedIndex();
    check(focus >= 0 && focus == ListView_GetNextItem(view, -1, LVNI_FOCUSED) &&
          list.Results()->data->FullPath(list.Results()->items[static_cast<size_t>(focus)]) == L"T:\\Report.txt",
          "reindexing preserves focus on the same file");
    const int mark = ListView_GetSelectionMark(view);
    check(mark >= 0 && list.Results()->data->Name(list.Results()->items[static_cast<size_t>(mark)]) == L"Docs",
          "sorting and reindexing preserve the shift-selection anchor");

    ListView_SetItemState(view, -1, 0, LVIS_SELECTED);
    check(ListView_GetSelectedCount(view) == 0 && list.SelectedCount() == 0,
          "native bulk deselection clears a partial selection");
    list.SelectAll();
    check(list.SelectedCount() == 5 && ListView_GetSelectedCount(view) == 5,
          "bulk selection agrees with the native list count");
    ListView_SetItemState(view, -1, 0, LVIS_SELECTED);
    check(ListView_GetSelectedCount(view) == 0 && list.SelectedCount() == 0,
          "native bulk deselection clears the displayed selection");

    setResults(data);
    check(list.PasteDestination() == LR"(T:\)", "paste without a selection uses the first result's parent");
    list.SelectRow(0);
    check(list.PasteDestination() == LR"(T:\Docs)", "paste targets a selected directory itself");
    list.SelectRow(1);
    check(list.PasteDestination() == LR"(T:\)", "paste beside a selected file keeps the absolute drive root");
    list.SelectRow(2);
    check(list.PasteDestination() == LR"(T:\)", "paste accepts the selected drive root");
    AttributeRefreshTests(check, list);
    DestroyWindow(parent);
}

LRESULT CALLBACK IndexProgressProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR ref) {
    if (msg == WM_APP_INDEX_PROGRESS) {
        ++*reinterpret_cast<int*>(ref);
        return 0;
    }
    return DefSubclassProc(hwnd, msg, w, l);
}

void IndexRefreshTests(Checks& check) {
    const std::wstring db = MakeTempFile(check);
    if (db.empty()) return;
    int progress = 0;
    const HWND messages = CreateWindowExW(0, WC_STATICW, L"", 0, 0, 0, 0, 0,
                                          HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    const bool observing = messages && SetWindowSubclass(messages, IndexProgressProc, 1, reinterpret_cast<DWORD_PTR>(&progress));
    auto original = Fixture();
    auto changed = std::make_shared<IndexData>(*original);
    changed->entries.Mut(1).size = 456;
    uint64_t bytes = 0;
    if (observing && SaveDb(db, *original, false, &bytes)) {
        Indexer indexer;
        Indexer::Options options;
        options.dbPath = db;
        options.updateAfterLoad = false;
        indexer.Start(messages, options);
        check(PumpUntil([&] { return progress && !indexer.Busy() && indexer.Ready(); }),
              "index worker loads the initial snapshot");
        const auto initial = indexer.Snapshot();
        check(SaveDb(db, *changed, false, &bytes), "refresh fixture publishes an updated database");
        const int beforeRefresh = progress;
        indexer.RequestRefresh();
        check(PumpUntil([&] { return progress > beforeRefresh && !indexer.Busy(); }),
              "manual refresh wakes the idle index worker");
        const auto refreshed = indexer.Snapshot();
        check(refreshed && refreshed == initial && refreshed->entries[1].size == 123 && !indexer.Stats().loadedFromDb,
              "manual refresh keeps the in-memory snapshot instead of reloading a replaced cache");
    } else {
        check(false, "index refresh fixture saves the first database");
    }
    if (messages) DestroyWindow(messages);
    DeleteFileW(db.c_str());
    DeleteFileW((db + L".lock").c_str());
}

void ExtensionSortTests(Checks& check) {
    VolumeData volume;
    volume.info.root = L"T:";
    Add(volume, L"T:", kNoParent, true, 1);
    auto file = [&](const wchar_t* name) { return Add(volume, name, 0, false, volume.entries.size() + 1); };
    const auto empty = file(L"README");
    const auto folder = Add(volume, L"folder.txt", 0, true, 3);
    const auto c = file(L"source.c"), h = file(L"header.h");
    const auto cpp1 = file(L"source.cpp"), cpp2 = file(L"another.CPP");
    const auto shorter = file(L"archive.tool");
    const auto longA = file(L"archive.toolalpha-a"), longB = file(L"archive.toolalpha-b");
    const auto unicode = file(L"archive.中文");
    std::vector<VolumeData> volumes{std::move(volume)};
    auto data = Merge(volumes, 0);
    const std::vector<uint32_t> input{h, empty, cpp2, longB, c, folder, longA, cpp1, shorter, unicode};
    auto asc = input, desc = input;
    SortItems(*data, asc, {SortCol::Ext, false}, nullptr);
    SortItems(*data, desc, {SortCol::Ext, true}, nullptr);
    check(asc == std::vector<uint32_t>{empty, folder, c, cpp2, cpp1, h, shorter, longA, longB, unicode},
          "extension sort uses full case-insensitive lexical order ascending with stable ties");
    check(desc == std::vector<uint32_t>{unicode, longB, longA, shorter, h, cpp2, cpp1, c, empty, folder},
          "extension sort reverses extension order while retaining ties");
}

std::shared_ptr<SearchResult> WaitForSearch(Searcher& search, uint64_t generation) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        auto result = search.Latest();
        if (result && result->generation == generation) return result;
        Sleep(1);
    } while (std::chrono::steady_clock::now() < until);
    return {};
}

void SearchRefinementTests(Checks& check) {
    VolumeData volume;
    volume.info.root = L"T:";
    Add(volume, L"T:", kNoParent, true, 1);
    for (const auto* name : {L"report.txt", L"reports.txt", L"report annual.txt", L"report Admin.doc", L"log.txt", L"报表年报.txt"})
        Add(volume, name, 0, false, volume.entries.size() + 1);
    std::vector<VolumeData> volumes{std::move(volume)};
    auto data = Merge(volumes, 0);
    Searcher search(nullptr);
    auto compare = [&](const wchar_t* text, const wchar_t* filter, MatchOpts opts = {}) {
        auto result = WaitForSearch(search, search.Request(text, data, {}, opts, filter));
        auto query = CompileQuery(text, opts, filter);
        std::vector<uint32_t> expected;
        SearchQuery(*data, *query, expected, [] { return false; });
        check(result && result->items == expected, "successive searches match the full scan in name order");
    };
    compare(L"rep", L"ext:txt");
    compare(L"report", L"ext:txt");
    compare(L"report ann", L"ext:txt");
    compare(L"report ant", L"ext:txt");
    compare(L"report ants", L"ext:txt");
    compare(L"report", L"ext:txt");
    compare(L"report|log", L"ext:txt");
    compare(L"report", L"");
    compare(L"report A", L"");
    compare(L"report Ad", L"ext:doc");
    compare(L"报", L"");
    compare(L"报表", L"");
    compare(L"report", L"", {.matchWholeWord = true});
    compare(L"reports", L"", {.matchWholeWord = true});
    compare(L"report", L"", {.matchRegex = true});
    compare(L"report|log", L"", {.matchRegex = true});
    compare(L"report", L"");
    compare(L"report*.txt", L"");
    compare(L"repo", L"");
    data = Fixture();
    compare(L"report", L"");
}

void NameOrderTests(Checks& check) {
    VolumeData v; v.info.root = L"T:";
    Add(v, L"T:", kNoParent, true, 1);
    for (const auto* name : {L"alpha.txt", L"Alpha.txt", L"ALPHA.txt", L"report.txt", L"Report.txt", L"中文.txt", L"z.txt"})
        Add(v, name, 0, false, v.entries.size() + 1);
    std::vector<VolumeData> vols; vols.push_back(std::move(v));
    auto d = Merge(vols, 0);
    for (const auto* query : {L"", L"txt", L"alpha", L"folder:", L"no-such-name"}) {
        auto q = CompileQuery(query);
        std::vector<uint32_t> matches;
        SearchQuery(*d, *q, matches, [] { return false; });
        for (bool desc : {false, true}) {
            auto reference = matches, fast = matches;
            SortItems(*d, reference, {SortCol::Name, desc}, nullptr);
            SortItems(*d, fast, {SortCol::Name, desc}, nullptr, true);
            check(fast == reference, "name-order fast path matches general sort (ties, Unicode, empty/subset)");
        }
    }
    // 真实搜索线程：切换到其他列后，再切回名称排序，缓存仍须是名称升序。
    Searcher search(nullptr);
    for (auto sort : {SortSpec{SortCol::Name, false}, SortSpec{SortCol::Size, true},
                      SortSpec{SortCol::Name, true}, SortSpec{SortCol::Name, false}}) {
        auto result = WaitForSearch(search, search.Request(L"", d, sort));
        auto reference = d->byName;
        SortItems(*d, reference, sort, nullptr);
        check(result && result->items == reference,
              "search thread reuses name-ordered cache across sort changes");
    }
}

double Millis(std::chrono::steady_clock::time_point begin) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
}

void Benchmark(Checks& check) {
    constexpr size_t count = 2260000;
    VolumeData v; v.info.root = L"T:"; v.info.mft = true;
    Add(v, L"T:", kNoParent, true, 1);
    wchar_t name[64];
    for (size_t i = 1; i < count; ++i) {
        swprintf_s(name, L"file_%07zu.txt", i);
        Add(v, name, 0, false, i + 1);
    }
    std::vector<VolumeData> vols; vols.push_back(std::move(v));
    auto d = Merge(vols, 0);
    vols.clear();
    for (bool desc : {false, true}) {
        std::vector<double> oldMs, fastMs;
        for (int pass = 0; pass < 6; ++pass) {
            // 交替执行，第一轮预热不计；计入结果复制，避免报告空操作的虚高倍数。
            for (int path = 0; path < 2; ++path) {
                const bool fast = ((pass + path) & 1) != 0;
                auto begin = std::chrono::steady_clock::now();
                auto items = d->byName;
                SortItems(*d, items, {SortCol::Name, desc}, nullptr, fast);
                auto ms = Millis(begin);
                check(desc ? std::equal(items.begin(), items.end(), d->byName.rbegin()) : items == d->byName,
                      "benchmark result order is unchanged");
                if (pass) (fast ? fastMs : oldMs).push_back(ms);
            }
        }
        std::sort(oldMs.begin(), oldMs.end()); std::sort(fastMs.begin(), fastMs.end());
        printf("[bench] %zu objects name %s: copy+sort median old=%.3f ms new=%.3f ms speedup=%.1fx\n",
               count, desc ? "descending" : "ascending", oldMs[2], fastMs[2], oldMs[2] / fastMs[2]);
    }
    printf("[bench] avoided name-sort arrays: %.2f MiB (name positions + sort keys; excludes merge scratch)\n",
           count * (sizeof(uint32_t) + 16.0) / (1024.0 * 1024.0));
    Searcher search(nullptr);
    std::vector<double> fullScan, refined;
    const auto query = CompileQuery(L"file_00123");
    std::vector<uint32_t> expected;
    SearchQuery(*d, *query, expected, [] { return false; });
    for (int pass = 0; pass < 6; ++pass) {
        for (int path = 0; path < 2; ++path) {
            const bool reuse = ((pass + path) & 1) != 0;
            // 两组都执行同一个最终查询；上一轮是否为可收窄前缀决定扫描范围。
            const auto previous = WaitForSearch(search, search.Request(reuse ? L"file_001" : L"file_002", d));
            const auto result = WaitForSearch(search, search.Request(L"file_00123", d));
            check(previous && previous->items.size() == 10000 && expected.size() == 100 && result && result->items == expected,
                  "continuous search benchmark returns the same matches with or without prefix reuse");
            if (pass && result) (reuse ? refined : fullScan).push_back(result->elapsedMs);
        }
    }
    if (fullScan.size() == 5 && refined.size() == 5) {
        std::sort(fullScan.begin(), fullScan.end());
        std::sort(refined.begin(), refined.end());
        printf("[bench] %zu objects, narrowed to 10000 candidates: full scan %.3f ms, refine %.3f ms (median)\n",
               count, fullScan[2], refined[2]);
    }
    LiveUpdater u(d);
    const auto begin = std::chrono::steady_clock::now();
    u.Apply(0, {}, {});
    const double emptyMs = Millis(begin);
    check(!u.Dirty() && u.LastStats().frnIndexMs == 0, "empty USN batch skips building FRN and child indexes");
    printf("[bench] empty USN batch: %.3f ms\n", emptyMs);
}
} // namespace

int OptimizationTest(bool benchmark) {
    InitFold();
    Checks check;
    MetadataTests(check);
    MovedInTests(check);
    GlobTests(check);
    QueryFilterTests(check);
    LaunchOptionTests(check);
    SelectionTests(check);
    IndexRefreshTests(check);
    ExtensionSortTests(check);
    SearchRefinementTests(check);
    NameOrderTests(check);
    if (benchmark) Benchmark(check);
    printf("[result] %s (%d failed)\n", check.failed ? "FAIL" : "PASS", check.failed);
    return check.failed ? 1 : 0;
}
} // namespace ff
