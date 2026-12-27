#include "stdafx.h"
#include "dashboard_window.h"
#include "report_exporter.h"
#include "report_selection.h"
#include "preferences.h"
#include "resource.h"
#include "i18n.h"

namespace fms
{
    // ---------------------------------------------------------------------------
    // Playback callback for auto-refresh
    // ---------------------------------------------------------------------------
    class DashboardWindow::PlaybackCallbackImpl : public play_callback_impl_base
    {
    public:
        explicit PlaybackCallbackImpl(DashboardWindow *owner)
            : play_callback_impl_base(flag_on_playback_stop), m_owner(owner)
        {
        }

        void on_playback_stop(play_control::t_stop_reason reason) override
        {
            // Auto-refresh dashboard when playback stops
            // Use a timer to delay the update, allowing async DB write to complete
            if (m_owner && m_owner->IsWindow())
            {
                m_owner->SetTimer(1, 200); // 200ms delay
            }
        }

    private:
        DashboardWindow *m_owner;
    };

    DashboardWindow *DashboardWindow::s_instance = nullptr;

    // ---------------------------------------------------------------------------
    // Open / Close
    // ---------------------------------------------------------------------------
    void DashboardWindow::Open()
    {
        if (s_instance && s_instance->IsWindow())
        {
            ::SetForegroundWindow(s_instance->m_hWnd);
            return;
        }
        delete s_instance;
        s_instance = new DashboardWindow();
        s_instance->Create(core_api::get_main_window());
        s_instance->ShowWindow(SW_SHOW);
    }

    void DashboardWindow::Close()
    {
        if (s_instance && s_instance->IsWindow())
            s_instance->DestroyWindow();
    }

    // ---------------------------------------------------------------------------
    // Window messages
    // ---------------------------------------------------------------------------
    BOOL DashboardWindow::OnInitDialog(CWindow, LPARAM)
    {
        m_viewMode = MONTH;
        m_period = DbManager::currentYM();
        SetDlgItemTextA(m_hWnd, IDC_BTN_MODE_TOGGLE, "Month");
        SetupListColumns();
        UpdatePeriodLabel();
        SetupExportLimitCombo();
        UpdateExportFormatButton();
        Populate();

        // Register playback callback for auto-refresh
        m_playback_callback = std::make_unique<PlaybackCallbackImpl>(this);

        return TRUE;
    }

    void DashboardWindow::OnClose()
    {
        // Modeless dialog: X button sends WM_CLOSE → destroy the window properly
        DestroyWindow();
    }

    void DashboardWindow::OnDestroy()
    {
        KillTimer(1); // Stop any pending timer
        KillTimer(2); // Stop export status restoration timer
        KillTimer(3); // Stop export format toggle status restoration timer
        m_playback_callback.reset();
        s_instance = nullptr; // the object deletes itself in OnFinalMessage
    }

    void DashboardWindow::OnFinalMessage(HWND)
    {
        delete this;
    }

    void DashboardWindow::OnTimer(UINT_PTR nIDEvent)
    {
        if (nIDEvent == 1)
        {
            KillTimer(1);
            Populate(); // Refresh after DB write completes
        }
        else if (nIDEvent == 2)
        {
            KillTimer(2);
            Populate(); // Restore normal status display (tracks count and listening time)
        }
        else if (nIDEvent == 3)
        {
            KillTimer(3);
            Populate(); // Restore normal status display after export format toggle
        }
    }

    void DashboardWindow::OnModeToggle(UINT, int, CWindow)
    {
        if (m_viewMode == MONTH)
        {
            // Switch to Year mode
            m_viewMode = YEAR;
            m_period = m_period.substr(0, 4); // "2026-02" -> "2026"
        }
        else if (m_viewMode == YEAR)
        {
            // Switch to Day mode
            m_viewMode = DAY;
            m_period = DbManager::currentYMD(); // Get today's date
        }
        else // DAY
        {
            // Switch to Month mode
            m_viewMode = MONTH;
            m_period = m_period.substr(0, 7); // "2026-03-04" -> "2026-03"
        }
        // Update button text based on current mode
        const char *btnText;
        if (m_viewMode == MONTH)
            btnText = "Month";
        else if (m_viewMode == YEAR)
            btnText = "Year";
        else
            btnText = "Day";
        SetDlgItemTextA(m_hWnd, IDC_BTN_MODE_TOGGLE, btnText);

        UpdatePeriodLabel();
        SetupListColumns(); // Update column header (先月比 ↔ 昨日比 ↔ 前年比)
        Populate();
    }

    void DashboardWindow::OnPrev(UINT, int, CWindow)
    {
        if (m_viewMode == MONTH)
        {
            int year = std::stoi(m_period.substr(0, 4));
            int month = std::stoi(m_period.substr(5, 2));
            if (--month == 0)
            {
                month = 12;
                --year;
            }
            char buf[8];
            snprintf(buf, sizeof(buf), "%04d-%02d", year, month);
            m_period = buf;
        }
        else if (m_viewMode == DAY)
        {
            int year = std::stoi(m_period.substr(0, 4));
            int month = std::stoi(m_period.substr(5, 2));
            int day = std::stoi(m_period.substr(8, 2));
            day--;
            if (day == 0)
            {
                month--;
                if (month == 0)
                {
                    month = 12;
                    year--;
                }
                // Last day of previous month
                static const int daysInMonth[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
                int leap = ((year % 4 == 0 && year % 100 != 0) || (year % 400 == 0)) ? 1 : 0;
                day = daysInMonth[month] + (month == 2 ? leap : 0);
            }
            char buf[11];
            snprintf(buf, sizeof(buf), "%04d-%02d-%02d", year, month, day);
            m_period = buf;
        }
        else // YEAR
        {
            int year = std::stoi(m_period);
            --year;
            m_period = std::to_string(year);
        }
        UpdatePeriodLabel();
        Populate();
    }

    void DashboardWindow::OnNext(UINT, int, CWindow)
    {
        if (m_viewMode == MONTH)
        {
            int year = std::stoi(m_period.substr(0, 4));
            int month = std::stoi(m_period.substr(5, 2));
            if (++month == 13)
            {
                month = 1;
                ++year;
            }
            char buf[8];
            snprintf(buf, sizeof(buf), "%04d-%02d", year, month);
            m_period = buf;
        }
        else if (m_viewMode == DAY)
        {
            int year = std::stoi(m_period.substr(0, 4));
            int month = std::stoi(m_period.substr(5, 2));
            int day = std::stoi(m_period.substr(8, 2));
            day++;
            // Simple month lengths (leap year not perfectly handled for edge cases)
            static const int daysInMonth[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
            int leap = ((year % 4 == 0 && year % 100 != 0) || (year % 400 == 0)) ? 1 : 0;
            int maxDay = daysInMonth[month] + (month == 2 ? leap : 0);
            if (day > maxDay)
            {
                day = 1;
                month++;
                if (month > 12)
                {
                    month = 1;
                    year++;
                }
            }
            char buf[11];
            snprintf(buf, sizeof(buf), "%04d-%02d-%02d", year, month, day);
            m_period = buf;
        }
        else // YEAR
        {
            int year = std::stoi(m_period);
            ++year;
            m_period = std::to_string(year);
        }
        UpdatePeriodLabel();
        Populate();
    }

    void DashboardWindow::OnDelete(UINT, int, CWindow)
    {
        HWND hList = GetDlgItem(IDC_LIST_TRACKS);
        if (!hList)
            return;

        // Collect all selected items
        std::vector<int> selectedIndices;
        int idx = -1;
        while ((idx = ListView_GetNextItem(hList, idx, LVNI_SELECTED)) != -1)
        {
            selectedIndices.push_back(idx);
        }

        if (selectedIndices.empty())
            return;

        // Copy first: a timer can refresh m_entries while the message box is open
        const std::string period = m_period;
        std::vector<MonthlyEntry> selected;
        for (int index : selectedIndices)
        {
            if (index >= 0 && index < static_cast<int>(m_entries.size()))
                selected.push_back(m_entries[index]);
        }

        const std::wstring message =
            L"Remove " + std::to_wstring(selected.size()) + L" selected track(s) from the statistics for " +
            std::wstring(period.begin(), period.end()) +
            L"?\n\nThe play history is kept. Reset recalculates the period and brings them back.";
        if (MessageBoxW(message.c_str(), L"Monthly Stats", MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) != IDOK)
            return;

        bool ok = true;
        for (const auto &entry : selected)
            ok = DbManager::get().deleteEntry(period, entry.track_crc) && ok;

        // Refresh the display
        Populate();
        if (!ok)
            SetStatus("Some tracks could not be removed. See the console for details.");
    }

    void DashboardWindow::OnReset(UINT, int, CWindow)
    {
        // Recalculate this period from play_log
        const bool ok = DbManager::get().refreshPeriod(m_period, m_viewMode == YEAR);
        Populate();
        if (!ok)
            SetStatus("Reset failed; nothing was changed. See the console for details.");
    }

    void DashboardWindow::SetupExportLimitCombo()
    {
        CComboBox combo(GetDlgItem(IDC_COMBO_EXPORT_LIMIT));
        const size_t current = normalizeTrackLimit(g_cfg_export_track_limit.get());
        for (int choice : kTrackLimitChoices)
        {
            const std::wstring text = choice == 0 ? L"All" : std::to_wstring(choice);
            const int idx = combo.AddString(text.c_str());
            if (static_cast<size_t>(choice) == current)
                combo.SetCurSel(idx);
        }
        // The resize helper shrinks the control to its closed height, so set the
        // drop-down list size explicitly.
        combo.SetMinVisible(static_cast<int>(std::size(kTrackLimitChoices)));
    }

    void DashboardWindow::OnExportLimitChanged(UINT, int, CWindow)
    {
        const int idx = CComboBox(GetDlgItem(IDC_COMBO_EXPORT_LIMIT)).GetCurSel();
        if (idx >= 0 && idx < static_cast<int>(std::size(kTrackLimitChoices)))
            g_cfg_export_track_limit = kTrackLimitChoices[idx];
    }

    void DashboardWindow::UpdateExportFormatButton()
    {
        HWND hBtn = GetDlgItem(IDC_BTN_EXPORT_FORMAT);
        if (hBtn)
        {
            const char *btnText = m_exportFormatIsSmartphone ? "Export: Smartphone (1080x1980)" : "Export: Desktop";
            SetDlgItemTextA(m_hWnd, IDC_BTN_EXPORT_FORMAT, btnText);
        }
        // The smartphone layout always lists the top 10 tracks
        ::EnableWindow(GetDlgItem(IDC_STATIC_EXPORT_LIMIT), !m_exportFormatIsSmartphone);
        ::EnableWindow(GetDlgItem(IDC_COMBO_EXPORT_LIMIT), !m_exportFormatIsSmartphone);
    }

    void DashboardWindow::OnToggleExportFormat(UINT, int, CWindow)
    {
        // Toggle between Desktop and Smartphone format
        m_exportFormatIsSmartphone = !m_exportFormatIsSmartphone;
        UpdateExportFormatButton();

        // Update status message
        const char *statusMsg = m_exportFormatIsSmartphone
                                    ? "Smartphone (1080x1980px, Top 5/10)"
                                    : "Desktop";
        SetStatus(statusMsg);

        // Schedule restoration of normal status display after 3 seconds
        SetTimer(3, 3000);
    }

    void DashboardWindow::OnExport(UINT, int, CWindow)
    {
        // Use the pre-selected format (m_exportFormatIsSmartphone)

        // Ask user for save location - use Downloads folder as default
        wchar_t htmlBuf[MAX_PATH] = {};

        // Get Downloads folder path using SHGetKnownFolderPath
        PWSTR pDownloadPath = nullptr;
        std::wstring initialPath;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &pDownloadPath)))
        {
            initialPath = pDownloadPath;
            CoTaskMemFree(pDownloadPath);
            initialPath += L"\\";
        }

        // Append default filename (with _smartphone suffix if applicable)
        std::string filenameSuffix = m_viewMode == YEAR ? ("year_" + m_period) : m_period;
        if (m_exportFormatIsSmartphone)
            filenameSuffix += "_smartphone";
        std::wstring defaultName = pfc::stringcvt::string_wide_from_utf8(
            ("report_" + filenameSuffix + ".html").c_str());
        initialPath += defaultName;
        wcsncpy_s(htmlBuf, MAX_PATH, initialPath.c_str(), _TRUNCATE);

        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = m_hWnd;
        ofn.lpstrFilter = L"HTML File\0*.html\0";
        ofn.lpstrFile = htmlBuf;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrDefExt = L"html";
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
        if (!GetSaveFileNameW(&ofn))
            return;

        std::wstring htmlPath = htmlBuf;

        const size_t trackLimit = m_exportFormatIsSmartphone
                                      ? kSmartphoneTrackLimit
                                      : normalizeTrackLimit(g_cfg_export_track_limit.get());
        const size_t artistLimit = m_exportFormatIsSmartphone ? kSmartphoneArtistLimit : kDesktopArtistLimit;

        // Collect album art only for entries shown in the report (runs on main thread, SDK access allowed)
        std::map<std::string, std::string> artMap =
            ReportExporter::collectArt(entriesNeedingArt(m_entries, trackLimit, artistLimit));

        // Generate HTML (Desktop or Smartphone format)
        const char *periodName = m_viewMode == MONTH ? "Monthly" : m_viewMode == DAY ? "Daily"
                                                                                : "Yearly";
        std::string periodLabel = std::string(periodName) + " Stats – " + m_period;
        std::string err = ReportExporter::exportHtml(periodLabel, m_entries, m_totalSeconds, htmlPath, artMap, m_exportFormatIsSmartphone, trackLimit);
        if (!err.empty())
        {
            SetStatus(err.c_str());
            return;
        }

        // Total time for the export confirmation message
        const double totalSeconds = m_totalSeconds;
        int hours = static_cast<int>(totalSeconds / 3600);
        int minutes = static_cast<int>((totalSeconds - hours * 3600) / 60);
        int seconds = static_cast<int>(totalSeconds - hours * 3600 - minutes * 60);

        std::string formatStr = m_exportFormatIsSmartphone ? " (Smartphone format)" : " (Desktop format)";
        std::string countStr = std::to_string(m_entries.size());
        if (trackLimit != 0 && trackLimit < m_entries.size())
            countStr = std::to_string(trackLimit) + " of " + countStr;
        std::string exportMsg = "Export succeeded." + formatStr + " (" + countStr +
                                " tracks, " + std::to_string(hours) + "h " + std::to_string(minutes) + "m " + std::to_string(seconds) + "s)";
        SetStatus(exportMsg.c_str());

        // Schedule restoration of normal status display after 3 seconds
        SetTimer(2, 3000);
    }
    void DashboardWindow::OnPreferences(UINT, int, CWindow)
    {
        // Open preferences page via foobar2000 API
        static const GUID guid_prefs = {0xf1a2b3c4, 0xd5e6, 0x4789, {0xa0, 0xb1, 0xc2, 0xd3, 0xe4, 0xf5, 0x00, 0x02}};
        static_api_ptr_t<ui_control>()->show_preferences(guid_prefs);
    }

    LRESULT DashboardWindow::OnColumnClick(LPNMHDR pnmh)
    {
        auto *pnmlv = reinterpret_cast<NMLISTVIEW *>(pnmh);
        if (pnmlv->iSubItem == m_sortCol)
            m_sortAsc = !m_sortAsc;
        else
        {
            m_sortCol = pnmlv->iSubItem;
            m_sortAsc = false;
        }

        SortEntries();
        FillList();
        return 0;
    }

    // ---------------------------------------------------------------------------
    // Helpers
    // ---------------------------------------------------------------------------
    void DashboardWindow::SetupListColumns()
    {
        HWND hList = GetDlgItem(IDC_LIST_TRACKS);

        // Clear existing columns
        while (ListView_DeleteColumn(hList, 0))
        {
        }

        ListView_SetExtendedListViewStyle(hList, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);

        struct Col
        {
            const wchar_t *name;
            int width;
        };

        // Adjust delta column label based on view mode
        const wchar_t *deltaLabel;
        if (m_viewMode == MONTH)
            deltaLabel = L"先月比"; // Month-over-Month
        else if (m_viewMode == DAY)
            deltaLabel = L"昨日比"; // Day-over-Day
        else                        // YEAR
            deltaLabel = L"前年比"; // Year-over-Year

        const Col cols[] = {
            {L"#", 40},
            {L"Title – Artist", 260},
            {L"Artist", 120},
            {L"Album", 120},
            {L"Plays", 60},
            {deltaLabel, 60},
        };
        LVCOLUMNW lvc{};
        lvc.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        lvc.fmt = LVCFMT_LEFT;
        int idx = 0;
        for (auto &c : cols)
        {
            lvc.pszText = const_cast<wchar_t *>(c.name);
            lvc.cx = c.width;
            ListView_InsertColumn(hList, idx++, &lvc);
        }
    }

    void DashboardWindow::Populate()
    {
        if (m_viewMode == MONTH)
            m_entries = DbManager::get().queryMonth(m_period);
        else if (m_viewMode == DAY)
            m_entries = DbManager::get().queryDay(m_period);
        else // YEAR
            m_entries = DbManager::get().queryYear(m_period);
        m_totalSeconds = DbManager::get().queryTotalSeconds(m_period);

        SortEntries();
        FillList();

        // Display total listening time
        const double totalSeconds = m_totalSeconds;
        int hours = static_cast<int>(totalSeconds / 3600);
        int minutes = static_cast<int>((totalSeconds - hours * 3600) / 60);
        int seconds = static_cast<int>(totalSeconds - hours * 3600 - minutes * 60);

        std::string statusText = "Tracks: " + std::to_string(m_entries.size()) +
                                 " | Total Listening Time: " + std::to_string(hours) + "h " + std::to_string(minutes) + "m " + std::to_string(seconds) + "s";
        SetStatus(statusText.c_str());
    }

    // Most played first, then by the clicked column
    void DashboardWindow::SortEntries()
    {
        std::stable_sort(m_entries.begin(), m_entries.end(), [](const MonthlyEntry &a, const MonthlyEntry &b)
                         { return a.playcount > b.playcount; });

        auto &e = m_entries;
        std::stable_sort(e.begin(), e.end(), [&](const MonthlyEntry &lhs, const MonthlyEntry &rhs)
                         {
        const MonthlyEntry &a = m_sortAsc ? lhs : rhs;
        const MonthlyEntry &b = m_sortAsc ? rhs : lhs;
        bool lt = false;
        switch (m_sortCol) {
            case 0: lt = false; break;                    // rank – most played first
            case 1: lt = a.title  < b.title;  break;
            case 2: lt = a.artist < b.artist; break;
            case 3: lt = a.album  < b.album;  break;
            case 4: lt = a.playcount < b.playcount; break;
            case 5: lt = (a.playcount - a.prev_playcount) < (b.playcount - b.prev_playcount); break;
            default: break;
        }
        return lt; });
    }

    void DashboardWindow::FillList()
    {
        HWND hList = GetDlgItem(IDC_LIST_TRACKS);
        ListView_DeleteAllItems(hList);

        int i = 0;
        for (auto &e : m_entries)
        {
            LVITEMW lvi{};
            lvi.mask = LVIF_TEXT;
            lvi.iItem = i;
            std::wstring rank = std::to_wstring(i + 1);
            lvi.pszText = &rank[0];
            ListView_InsertItem(hList, &lvi);

            auto setCol = [&](int col, const std::string &txt)
            {
                std::wstring w = pfc::stringcvt::string_wide_from_utf8(txt.c_str());
                ListView_SetItemText(hList, lvi.iItem, col, &w[0]);
            };
            std::string title_artist = e.title + " – " + e.artist;
            setCol(1, title_artist);
            setCol(2, e.artist);
            setCol(3, e.album);
            setCol(4, std::to_string(e.playcount));
            int64_t delta = e.playcount - e.prev_playcount;
            setCol(5, (delta >= 0 ? "+" : "") + std::to_string(delta));
            ++i;
        }
    }

    void DashboardWindow::UpdatePeriodLabel()
    {
        SetDlgItemTextA(m_hWnd, IDC_STATIC, m_period.c_str());
    }

    void DashboardWindow::SetStatus(const char *msg)
    {
        uSetDlgItemText(m_hWnd, IDC_STATIC_STATUS, msg);
    }

    // ---------------------------------------------------------------------------
    // Main menu command "View > Monthly Stats..."
    // ---------------------------------------------------------------------------
    static const GUID guid_mainmenu_group = {0xf1a2b3c4, 0xd5e6, 0x4789, {0xa0, 0xb1, 0xc2, 0xd3, 0xe4, 0xf5, 0x00, 0x03}};
    static const GUID guid_cmd_open_stats = {0xf1a2b3c4, 0xd5e6, 0x4789, {0xa0, 0xb1, 0xc2, 0xd3, 0xe4, 0xf5, 0x00, 0x04}};

    class FmsMainMenuCmd : public mainmenu_commands
    {
    public:
        t_uint32 get_command_count() override { return 1; }
        GUID get_command(t_uint32) override { return guid_cmd_open_stats; }
        void get_name(t_uint32, pfc::string_base &out) override { out = "Monthly Stats..."; }
        bool get_description(t_uint32, pfc::string_base &out) override
        {
            out = "Open the Monthly Stats dashboard window.";
            return true;
        }
        bool get_display(t_uint32 idx, pfc::string_base &out, t_uint32 &flags) override
        {
            get_name(idx, out);
            flags = 0;
            return true;
        }
        GUID get_parent() override { return mainmenu_groups::view; }
        void execute(t_uint32, mainmenu_commands::ctx_t) override
        {
            DashboardWindow::Open();
        }
    };

    static mainmenu_commands_factory_t<FmsMainMenuCmd> g_mainMenuCmd;

} // namespace fms
