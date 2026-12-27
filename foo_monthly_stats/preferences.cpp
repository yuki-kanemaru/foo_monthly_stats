#include "stdafx.h"
#include "preferences.h"
#include "db_manager.h"
#include "resource.h"

// ---------------------------------------------------------------------------
// GUIDs – generated uniquely for foo_monthly_stats
// ---------------------------------------------------------------------------
static constexpr GUID guid_cfg_db_path = {0xf1a2b3c4, 0xd5e6, 0x4789, {0xa0, 0xb1, 0xc2, 0xd3, 0xe4, 0xf5, 0x00, 0x05}};
// 0x06-0x08 were used by settings removed in v1.8.0; do not reuse them.
static constexpr GUID guid_cfg_export_track_limit = {0xf1a2b3c4, 0xd5e6, 0x4789, {0xa0, 0xb1, 0xc2, 0xd3, 0xe4, 0xf5, 0x00, 0x09}};
static constexpr GUID guid_preferences_page = {0xf1a2b3c4, 0xd5e6, 0x4789, {0xa0, 0xb1, 0xc2, 0xd3, 0xe4, 0xf5, 0x00, 0x02}};

namespace fms
{

    // ---------------------------------------------------------------------------
    // Persisted settings
    // ---------------------------------------------------------------------------
    cfg_var_modern::cfg_string g_cfg_db_path(guid_cfg_db_path, "");
    cfg_var_modern::cfg_int g_cfg_export_track_limit(guid_cfg_export_track_limit, 0);

    void dbLog(const std::string &message)
    {
        console::print(message.c_str());
    }

    // The path in use since startup; a changed setting applies after a restart
    static std::string g_startupDbPath;

    std::string effectiveDbPath()
    {
        pfc::string8 v = g_cfg_db_path.get();
        if (v.is_empty())
        {
            pfc::string8 profile;
            filesystem::g_get_native_path(core_api::get_profile_path(), profile);
            return std::string(profile.c_str()) + "\\foo_monthly_stats.db";
        }
        return v.c_str();
    }

    // ---------------------------------------------------------------------------
    // initquit – lifecycle management
    // ---------------------------------------------------------------------------
    class FmsInitQuit : public initquit
    {
    public:
        void on_init() override
        {
            auto path = effectiveDbPath();
            g_startupDbPath = path;
            if (!DbManager::get().open(path.c_str()))
            {
                FB2K_console_formatter() << "foo_monthly_stats: Failed to open DB at " << path.c_str();
                pfc::string8 msg;
                msg << "The statistics database could not be opened, so plays are not being recorded.\n\n"
                    << path.c_str() << "\n\nSee the console for details.";
                popup_message::g_show(msg, "Monthly Stats");
            }
        }
        void on_quit() override
        {
            DbManager::get().close();
        }
    };
    static initquit_factory_t<FmsInitQuit> g_initQuit;

    // ---------------------------------------------------------------------------
    // Preferences dialog
    // ---------------------------------------------------------------------------

    class CPreferencesDlg
        : public CDialogImpl<CPreferencesDlg>,
          public preferences_page_instance
    {
    public:
        enum
        {
            IDD = IDD_PREFERENCES
        };

        CPreferencesDlg(preferences_page_callback::ptr cb) : m_callback(cb) {}

        // preferences_page_instance
        t_uint32 get_state() override
        {
            t_uint32 state = preferences_state::resettable | preferences_state::dark_mode_supported;
            if (HasChanged())
                state |= preferences_state::changed;
            if (effectiveDbPath() != g_startupDbPath)
                state |= preferences_state::needs_restart;
            return state;
        }
        fb2k::hwnd_t get_wnd() override { return m_hWnd; }

        void apply() override
        {
            // DB path
            CString dbPath;
            GetDlgItemText(IDC_EDIT_DB_PATH, dbPath);
            g_cfg_db_path = pfc::stringcvt::string_utf8_from_os(dbPath);

            OnChanged();
        }

        void reset() override
        {
            SetDlgItemText(IDC_EDIT_DB_PATH, L"");
            OnChanged();
        }

        BEGIN_MSG_MAP_EX(CPreferencesDlg)
        MSG_WM_INITDIALOG(OnInitDialog)
        COMMAND_HANDLER_EX(IDC_EDIT_DB_PATH, EN_CHANGE, OnChange)
        COMMAND_HANDLER_EX(IDC_BTN_BROWSE_DB, BN_CLICKED, OnBrowseDb)
        END_MSG_MAP()

    private:
        BOOL OnInitDialog(CWindow, LPARAM)
        {
            m_dark.AddDialogWithControls(*this);

            // DB path
            pfc::string8 dbPath = g_cfg_db_path.get();
            SetDlgItemText(IDC_EDIT_DB_PATH, pfc::stringcvt::string_os_from_utf8(dbPath));

            return FALSE;
        }

        void OnChange(UINT, int, CWindow) { OnChanged(); }

        void OnBrowseDb(UINT, int, CWindow)
        {
            OPENFILENAME ofn{};
            wchar_t buf[MAX_PATH] = {};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = m_hWnd;
            ofn.lpstrFilter = L"SQLite DB\0*.db\0All Files\0*.*\0";
            ofn.lpstrFile = buf;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
            if (GetSaveFileName(&ofn))
                SetDlgItemText(IDC_EDIT_DB_PATH, buf);
            OnChanged();
        }

        bool HasChanged()
        {
            CString dlgDbPath;
            GetDlgItemText(IDC_EDIT_DB_PATH, dlgDbPath);
            pfc::string8 curDb = g_cfg_db_path.get();
            return CString(pfc::stringcvt::string_os_from_utf8(curDb)) != dlgDbPath;
        }

        void OnChanged() { m_callback->on_state_changed(); }

        preferences_page_callback::ptr m_callback;
        fb2k::CDarkModeHooks m_dark;
    };

    class FmsPreferencesPage : public preferences_page_impl<CPreferencesDlg>
    {
    public:
        const char *get_name() override { return "Monthly Stats"; }
        GUID get_guid() override { return guid_preferences_page; }
        GUID get_parent_guid() override { return preferences_page::guid_tools; }
    };

    static preferences_page_factory_t<FmsPreferencesPage> g_prefsFactory;

} // namespace fms
