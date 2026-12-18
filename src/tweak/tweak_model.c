#include "tweak_model.h"
#include "winkit_common.h"
#include <cui/cui.h>
#include <yyjson.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Registry, Service & System Operations Catalog ----------------
 * Informed by hellzerg/optimizer with full live evaluation and clean revert paths.
 */

/* --- Privacy & Telemetry --- */

static const tweak_op op_advertising_id[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\AdvertisingInfo", "Enabled",
      0, 1, NULL, NULL, true },
};

static const tweak_op op_tailored_exp[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Privacy",
      "TailoredExperiencesWithDiagnosticDataEnabled",
      0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "DisableTailoredExperiencesWithDiagnosticData",
      1, 0, NULL, NULL, false },
};

static const tweak_op op_start_suggestions[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "SubscribedContent-338388Enabled", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "SubscribedContent-338389Enabled", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "SubscribedContent-338393Enabled", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "SubscribedContent-353694Enabled", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "SubscribedContent-353696Enabled", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "SubscribedContent-310093Enabled", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "SystemPaneSuggestionsEnabled", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "SoftLandingEnabled", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\UserProfileEngagement",
      "ScoobeSystemSettingEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Notifications\\Settings\\Windows.SystemToast.Suggested",
      "Enabled", 0, 1, NULL, NULL, false },
};

static const tweak_op op_telemetry[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\DataCollection",
      "AllowTelemetry", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\DataCollection",
      "AllowTelemetry", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\DataCollection",
      "MaxTelemetryAllowed", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\DataCollection",
      "DoNotShowFeedbackNotifications", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\SQMClient\\Windows",
      "CEIPEnable", 0, 1, NULL, NULL, false },
};

static const tweak_op op_telemetry_services[] = {
    { TWEAK_OP_SERVICE_START, TWEAK_HIVE_HKLM, "DiagTrack", "Start",
      4, 2, NULL, NULL, true },
    { TWEAK_OP_SERVICE_START, TWEAK_HIVE_HKLM, "dmwappushservice", "Start",
      4, 3, NULL, NULL, true },
    { TWEAK_OP_SERVICE_START, TWEAK_HIVE_HKLM, "diagnosticshub.standardcollector.service", "Start",
      4, 3, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Control\\WMI\\AutoLogger\\SQMLogger",
      "Start", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\AppCompat",
      "AITEnable", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\AppCompat",
      "DisableInventory", 1, 0, NULL, NULL, false },
};

static const tweak_op op_error_reporting[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\Windows Error Reporting",
      "Disabled", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\Windows Error Reporting",
      "Disabled", 1, 0, NULL, NULL, false },
    { TWEAK_OP_SERVICE_START, TWEAK_HIVE_HKLM, "WerSvc", "Start",
      4, 3, NULL, NULL, true },
};

static const tweak_op op_activity_history[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\System",
      "EnableActivityFeed", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\System",
      "PublishUserActivities", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\System",
      "UploadUserActivities", 0, 1, NULL, NULL, false },
};

static const tweak_op op_cloud_clipboard[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\System",
      "AllowCrossDeviceClipboard", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\System",
      "AllowClipboardHistory", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Clipboard",
      "EnableClipboardHistory", 0, 1, NULL, NULL, false },
};

static const tweak_op op_location_tracking[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\LocationAndSensors",
      "DisableLocation", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\LocationAndSensors",
      "DisableLocationScripting", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\LocationAndSensors",
      "DisableWindowsLocationProvider", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\FindMyDevice",
      "AllowFindMyDevice", 0, 1, NULL, NULL, false },
};

static const tweak_op op_ink_typing_telemetry[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\InputPersonalization",
      "RestrictImplicitTextCollection", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\InputPersonalization",
      "RestrictImplicitInkCollection", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\InputPersonalization\\TrainedDataStore",
      "HarvestContacts", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Input\\TIPC",
      "Enabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Personalization\\Settings",
      "AcceptedPrivacyPolicy", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Speech_OneCore\\Settings\\OnlineSpeechPrivacy",
      "HasAccepted", 0, 1, NULL, NULL, false },
};

static const tweak_op op_feedback_prompts[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Siuf\\Rules",
      "NumberOfSIUFInPeriod", 0, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Siuf\\Rules",
      "PeriodInNanoSeconds", 0, 0, NULL, NULL, false },
};

static const tweak_op op_bing_search[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Policies\\Microsoft\\Windows\\Explorer",
      "DisableSearchBoxSuggestions", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Search",
      "BingSearchEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\SearchSettings",
      "IsDeviceSearchHistoryEnabled", 0, 1, NULL, NULL, false },
};

static const tweak_op op_telemetry_tasks[] = {
    { TWEAK_OP_TELEMETRY_TASKS, TWEAK_HIVE_HKLM,
      "Task Scheduler", "Telemetry Tasks", 0, 1,
      "Disable 8 Windows telemetry scheduled tasks",
      "Enable 8 Windows telemetry scheduled tasks", true },
};

static const tweak_op op_consumer_ads[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\CloudContent",
      "DisableConsumerAccountStateContent", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\CloudContent",
      "DisableWindowsConsumerFeatures", 1, 0, NULL, NULL, false },
};

/* --- AI Features (from Raphire/Win11Debloat) --- */

static const tweak_op op_copilot[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "ShowCopilotButton", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Policies\\Microsoft\\Windows\\WindowsCopilot",
      "TurnOffWindowsCopilot", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsCopilot",
      "TurnOffWindowsCopilot", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "CopilotPWAPin", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "ShowCopilotNudges", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Blocked",
      "{CB3B0003-8088-4EDE-8769-8B354AB2FF8C}", 0, 0, "", NULL, false },
};

static const tweak_op op_recall[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Policies\\Microsoft\\Windows\\WindowsAI",
      "DisableAIDataAnalysis", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsAI",
      "DisableAIDataAnalysis", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsAI",
      "AllowRecallEnablement", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsAI",
      "TurnOffSavingSnapshots", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Policies\\Microsoft\\Windows\\WindowsAI",
      "DisableClickToDo", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsAI",
      "DisableClickToDo", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "RecallPin", 0, 1, NULL, NULL, false },
};

static const tweak_op op_ai_svc[] = {
    { TWEAK_OP_SERVICE_START, TWEAK_HIVE_HKLM, "WSAIFabricSvc", "Start",
      3, 2, NULL, NULL, true },
};

static const tweak_op op_edge_ai[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge", "HubsSidebarEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge", "CopilotPageContext", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge", "CopilotCDPPageContext", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge", "Microsoft365CopilotChatIconEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge", "NewTabPageBingChatEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge", "ComposeInlineEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge", "EdgeHistoryAISearchEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge", "BuiltInAIAPIsEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge", "AIGenThemesEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge", "ShareBrowsingHistoryWithCopilotSearchAllowed", 0, 1, NULL, NULL, false },
};

static const tweak_op op_paint_ai[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\Paint", "DisableCocreator", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\Paint", "DisableGenerativeFill", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\Paint", "DisableImageCreator", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\Paint", "DisableGenerativeErase", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\Paint", "DisableRemoveBackground", 1, 0, NULL, NULL, false },
};

static const tweak_op op_notepad_ai[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\WindowsNotepad", "DisableAIFeatures", 1, 0, NULL, NULL, false },
};

static const tweak_op op_edge_telemetry[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge",
      "PersonalizationReportingEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge",
      "UserFeedbackAllowed", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge",
      "MetricsReportingEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge",
      "Edge3PSerpTelemetryEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge",
      "SpotlightExperiencesAndRecommendationsEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge",
      "DefaultBrowserSettingsCampaignEnabled", 0, 1, NULL, NULL, false },
};

static const tweak_op op_edge_first_run[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge",
      "HideFirstRunExperience", 1, 0, NULL, NULL, false },
};

static const tweak_op op_chrome_telemetry[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Google\\Chrome",
      "MetricsReportingEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Google\\Chrome",
      "UserFeedbackAllowed", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Google\\Chrome",
      "DeviceMetricsReportingEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Google\\Chrome",
      "ChromeCleanupEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Google\\Chrome",
      "ChromeCleanupReportingEnabled", 0, 1, NULL, NULL, false },
};

static const tweak_op op_firefox_telemetry[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Mozilla\\Firefox",
      "DisableTelemetry", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Mozilla\\Firefox",
      "DisableDefaultBrowserAgent", 1, 0, NULL, NULL, false },
};

static const tweak_op op_vs_telemetry[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\VisualStudio\\Telemetry",
      "TurnOffSwitch", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\VisualStudio\\Feedback",
      "DisableFeedbackDialog", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\VisualStudio\\Feedback",
      "DisableEmailInput", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\VisualStudio\\Feedback",
      "DisableScreenshotCapture", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\VisualStudio\\SQM",
      "OptIn", 0, 1, NULL, NULL, false },
};

static const tweak_op op_nvidia_telemetry[] = {
    { TWEAK_OP_SERVICE_START, TWEAK_HIVE_HKLM, "NvTelemetryContainer", "Start",
      4, 2, NULL, NULL, true },
};

/* --- UI & Explorer --- */

static const tweak_op op_show_file_ext[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "HideFileExt", 0, 1, NULL, NULL, true },
};

static const tweak_op op_show_hidden[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "Hidden", 1, 2, NULL, NULL, true },
};

static const tweak_op op_explorer_this_pc[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "LaunchTo", 1, 2, NULL, NULL, true },
};

static const tweak_op op_explorer_compact[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "UseCompactMode", 1, 0, NULL, NULL, true },
};

static const tweak_op op_quick_access_history[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer",
      "ShowRecent", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer",
      "ShowFrequent", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "ShowSyncProviderNotifications", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\OperationStatusManager",
      "EnthusiastMode", 1, 0, NULL, NULL, true },
};

static const tweak_op op_classic_context_menu[] = {
    { TWEAK_OP_REG_KEY_DEFAULT_EMPTY, TWEAK_HIVE_HKCU,
      "Software\\Classes\\CLSID\\{86ca1aa0-34aa-4e8b-a509-50c905bae2a2}\\InprocServer32",
      "", 0, 0, "", NULL, false },
};

static const tweak_op op_remove_cast_to_device[] = {
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Blocked",
      "{7AD84985-87B4-4a16-BE58-8B72A5B390F7}", 0, 0, "Play to Menu", NULL, false },
};

static const tweak_op op_hide_taskbar_search[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Search",
      "SearchboxTaskbarMode", 0, 1, NULL, NULL, true },
};

static const tweak_op op_hide_task_view[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "ShowTaskViewButton", 0, 1, NULL, NULL, true },
};

static const tweak_op op_hide_widgets[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "TaskbarDa", 0, 1, NULL, NULL, true },
};

static const tweak_op op_hide_taskbar_chat[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "TaskbarMn", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer",
      "HideSCAMeetNow", 1, 0, NULL, NULL, false },
};

static const tweak_op op_taskbar_left[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "TaskbarAl", 0, 1, NULL, NULL, true },
};

static const tweak_op op_taskbar_end_task[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced\\TaskbarDeveloperSettings",
      "TaskbarEndTask", 1, 0, NULL, NULL, false },
};

static const tweak_op op_show_all_tray_icons[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer",
      "EnableAutoTray", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_SUBKEYS_DWORD, TWEAK_HIVE_HKCU,
      "Control Panel\\NotifyIconSettings",
      "IsPromoted", 1, 0, NULL, NULL, true },
};

static const tweak_op op_disable_snap_assist[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "SnapAssist", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "EnableSnapAssistFlyout", 0, 1, NULL, NULL, true },
};

static const tweak_op op_disable_aero_shake[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
      "DisallowShaking", 1, 0, NULL, NULL, true },
};

static const tweak_op op_verbose_login[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System",
      "verbosestatus", 1, 0, NULL, NULL, false },
};

/* --- Performance & System --- */

static const tweak_op op_menu_delay[] = {
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Desktop",
      "MenuShowDelay", 0, 0, "20", "400", true },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Mouse",
      "MouseHoverTime", 0, 0, "20", "400", true },
};

static const tweak_op op_faster_shutdown[] = {
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Desktop", "AutoEndTasks", 0, 0, "1", NULL, false },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Desktop", "HungAppTimeout", 0, 0, "1000", NULL, false },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Desktop", "WaitToKillAppTimeout", 0, 0, "2000", NULL, false },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Desktop", "LowLevelHooksTimeout", 0, 0, "1000", NULL, false },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Control", "WaitToKillServiceTimeout", 0, 0, "2000", "5000", true },
};

static const tweak_op op_startup_delay[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Serialize",
      "StartupDelayInMSec", 0, 0, NULL, NULL, false },
};

static const tweak_op op_bg_apps[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\BackgroundAccessApplications",
      "GlobalUserDisabled", 1, 0, NULL, NULL, true },
};

static const tweak_op op_disable_transparency[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
      "EnableTransparency", 0, 1, NULL, NULL, true },
};

static const tweak_op op_enable_long_paths[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Control\\FileSystem",
      "LongPathsEnabled", 1, 0, NULL, NULL, true },
};

static const tweak_op op_ntfs_timestamp[] = {
    { TWEAK_OP_FSUTIL_LAST_ACCESS, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Control\\FileSystem",
      "NtfsDisableLastAccessUpdate", 1, 2,
      "fsutil behavior set disablelastaccess 1",
      "fsutil behavior set disablelastaccess 2", true },
};

static const tweak_op op_periodic_reg_backup[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Configuration Manager",
      "EnablePeriodicBackup", 1, 0, NULL, NULL, false },
};

static const tweak_op op_high_perf_power[] = {
    { TWEAK_OP_POWER_HIGH_PERF, TWEAK_HIVE_HKLM,
      "powercfg", "ActiveScheme", 0, 0,
      "High Performance (8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c)",
      "Balanced (381b4222-f694-41f0-9685-ff5bb260df2e)", true },
};

static const tweak_op op_disable_hibernate[] = {
    { TWEAK_OP_HIBERNATE_OFF, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Control\\Power",
      "HibernateEnabled", 0, 1, "powercfg /hibernate off", "powercfg /hibernate on", true },
};

static const tweak_op op_disable_superfetch[] = {
    { TWEAK_OP_SERVICE_START, TWEAK_HIVE_HKLM, "SysMain", "Start",
      4, 2, NULL, NULL, true },
};

static const tweak_op op_disable_search_indexing[] = {
    { TWEAK_OP_SERVICE_START, TWEAK_HIVE_HKLM, "WSearch", "Start",
      4, 2, NULL, NULL, true },
};

static const tweak_op op_utc_time[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Control\\TimeZoneInformation",
      "RealTimeIsUniversal", 1, 0, NULL, NULL, false },
};

static const tweak_op op_disable_modern_standby[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Control\\Power",
      "PlatformAoAcOverride", 0, 1, NULL, NULL, false },
};

static const tweak_op op_disable_print_spooler[] = {
    { TWEAK_OP_SERVICE_START, TWEAK_HIVE_HKLM, "Spooler", "Start",
      3, 2, NULL, NULL, true },
};

static const tweak_op op_disable_fax_service[] = {
    { TWEAK_OP_SERVICE_START, TWEAK_HIVE_HKLM, "Fax", "Start",
      4, 3, NULL, NULL, true },
};

static const tweak_op op_edge_startup_boost[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge",
      "StartupBoostEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge",
      "BackgroundModeEnabled", 0, 1, NULL, NULL, false },
};

static const tweak_op op_powershell_scripts[] = {
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\PowerShell\\1\\ShellIds\\Microsoft.PowerShell",
      "ExecutionPolicy", 0, 0, "RemoteSigned", NULL, false },
};

static const tweak_op op_disable_uac[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System",
      "EnableLUA", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System",
      "ConsentPromptBehaviorAdmin", 0, 5, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System",
      "PromptOnSecureDesktop", 0, 1, NULL, NULL, true },
};

static const tweak_op op_disable_smartscreen[] = {
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer",
      "SmartScreenEnabled", 0, 0, "Off", "Warn", true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\System",
      "EnableSmartScreen", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\AppHost",
      "EnableWebContentEvaluation", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge",
      "SmartScreenEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Edge",
      "SmartScreenPuaEnabled", 0, 1, NULL, NULL, false },
};

/* --- Gaming & Input --- */

static const tweak_op op_game_mode[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\GameBar",
      "AutoGameModeEnabled", 1, 0, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\GameBar",
      "AllowAutoGameMode", 1, 0, NULL, NULL, true },
};

static const tweak_op op_mmcss_gaming[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Multimedia\\SystemProfile",
      "SystemResponsiveness", 10, 20, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Multimedia\\SystemProfile\\Tasks\\Games",
      "GPU Priority", 8, 8, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Multimedia\\SystemProfile\\Tasks\\Games",
      "Priority", 6, 2, NULL, NULL, true },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Multimedia\\SystemProfile\\Tasks\\Games",
      "Scheduling Category", 0, 0, "High", "Medium", true },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Multimedia\\SystemProfile\\Tasks\\Games",
      "SFIO Priority", 0, 0, "High", "Normal", true },
};

static const tweak_op op_disable_gamedvr_capture[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\GameDVR",
      "AppCaptureEnabled", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "System\\GameConfigStore",
      "GameDVR_Enabled", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\GameDVR",
      "AllowGameDVR", 0, 1, NULL, NULL, false },
};

static const tweak_op op_optimize_fse[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "System\\GameConfigStore",
      "GameDVR_FSEBehaviorMode", 2, 0, NULL, NULL, true },
};

static const tweak_op op_mouse_accel[] = {
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Mouse", "MouseSpeed", 0, 0, "0", "1", true },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Mouse", "MouseThreshold1", 0, 0, "0", "6", true },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Mouse", "MouseThreshold2", 0, 0, "0", "10", true },
};

static const tweak_op op_sticky_keys[] = {
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Accessibility\\StickyKeys",
      "Flags", 0, 0, "506", "510", true },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Accessibility\\Keyboard Response",
      "Flags", 0, 0, "122", "126", true },
    { TWEAK_OP_REG_SZ, TWEAK_HIVE_HKCU,
      "Control Panel\\Accessibility\\ToggleKeys",
      "Flags", 0, 0, "58", "62", true },
};

static const tweak_op op_gamebar_tips[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\GameBar",
      "ShowStartupPanel", 0, 1, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\GameBar",
      "UseNexusForGameBarEnabled", 0, 1, NULL, NULL, true },
};

static const tweak_op op_hags[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Control\\GraphicsDrivers",
      "HwSchMode", 2, 1, NULL, NULL, true },
};

static const tweak_op op_disable_vbs[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Control\\DeviceGuard",
      "EnableVirtualizationBasedSecurity", 0, 1, NULL, NULL, false },
};

/* --- Network & Updates --- */

static const tweak_op op_delivery_opt_p2p[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\DeliveryOptimization",
      "DODownloadMode", 0, 1, NULL, NULL, false },
};

static const tweak_op op_no_auto_reboot[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsUpdate\\AU",
      "NoAutoRebootWithLoggedOnUsers", 1, 0, NULL, NULL, false },
};

static const tweak_op op_exclude_drivers_wu[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsUpdate",
      "ExcludeWUDriversInQualityUpdate", 1, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\WindowsUpdate\\UX\\Settings",
      "ExcludeWUDriversInQualityUpdate", 1, 0, NULL, NULL, false },
};

static const tweak_op op_store_auto_updates[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\WindowsStore",
      "AutoDownload", 2, 4, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "SilentInstalledAppsEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "PreInstalledAppsEnabled", 0, 1, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKCU,
      "Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager",
      "OemPreInstalledAppsEnabled", 0, 1, NULL, NULL, false },
};

static const tweak_op op_auto_updates_notify[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\WindowsUpdate\\AU",
      "AUOptions", 2, 0, NULL, NULL, false },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\WindowsUpdate\\UX\\Settings",
      "UxOption", 1, 0, NULL, NULL, false },
};

static const tweak_op op_network_throttling[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Multimedia\\SystemProfile",
      "NetworkThrottlingIndex", 0xFFFFFFFFu, 10u, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SOFTWARE\\Policies\\Microsoft\\Windows\\Psched",
      "NonBestEffortLimit", 0, 80, NULL, NULL, false },
};

static const tweak_op op_disable_smbv1[] = {
    { TWEAK_OP_SERVICE_START, TWEAK_HIVE_HKLM, "MRxSmb10", "Start",
      4, 2, NULL, NULL, true },
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Services\\LanmanServer\\Parameters",
      "SMB1", 0, 1, NULL, NULL, false },
};

static const tweak_op op_enable_rdp[] = {
    { TWEAK_OP_REG_DWORD, TWEAK_HIVE_HKLM,
      "SYSTEM\\CurrentControlSet\\Control\\Terminal Server",
      "fDenyTSConnections", 0, 1, NULL, NULL, true },
    { TWEAK_OP_FIREWALL_RULE_GROUP, TWEAK_HIVE_HKLM,
      "@FirewallAPI.dll,-28752", "Remote Desktop", 1, 0, NULL, NULL, true },
};

#define TWEAK_OPS(arr) (arr), (sizeof(arr) / sizeof((arr)[0]))

static const tweak_def k_tweaks[] = {
    /* ================= Privacy & Telemetry ================= */
    {
        "disable_advertising_id", "Disable Advertising ID",
        "Stops Windows from assigning a unique advertising ID for personalized ads across apps.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        false, false, false, TWEAK_OPS(op_advertising_id)
    },
    {
        "disable_tailored_experiences", "Disable Tailored Experiences",
        "Stops Microsoft from using diagnostic data for personalized tips and ad recommendations.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        false, false, false, TWEAK_OPS(op_tailored_exp)
    },
    {
        "disable_start_suggestions", "Disable Start Menu Ads, Tips & Setup Nags",
        "Hides promotional Start/Lock Screen suggestions, suggested toast ads, and \"Finish setting up\" prompts.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        false, false, false, TWEAK_OPS(op_start_suggestions)
    },
    {
        "disable_telemetry", "Minimize Windows Telemetry & CEIP",
        "Sets Windows DataCollection AllowTelemetry/MaxTelemetryAllowed to 0 and turns off CEIP & feedback policies.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_telemetry)
    },
    {
        "disable_telemetry_services", "Disable Telemetry Services (DiagTrack & WAP Push)",
        "Stops and disables DiagTrack, dmwappushservice, Diagnostics Hub, SQMLogger, and AppCompat inventory.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_ADVANCED,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_telemetry_services)
    },
    {
        "disable_telemetry_tasks", "Disable Telemetry Scheduled Tasks (8 Tasks)",
        "Disables Compatibility Appraiser, ProgramDataUpdater, StartupAppTask, CEIP Consolidator/UsbCeip, DiskDiagnosticDataCollector, and Autochk Proxy.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_telemetry_tasks)
    },
    {
        "disable_consumer_ads", "Disable Consumer Auto-Install & Settings 365 Ads",
        "Blocks Windows from auto-installing promoted Microsoft Store bloat and hides Microsoft 365 upsell banners in Settings.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_consumer_ads)
    },
    {
        "disable_error_reporting", "Disable Windows Error Reporting (WER)",
        "Stops Windows from collecting crash reports and uploading diagnostic error logs to Microsoft.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_error_reporting)
    },
    {
        "disable_activity_history", "Disable Activity History Upload",
        "Prevents Windows from collecting and syncing app usage and browsing activity to Microsoft.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_activity_history)
    },
    {
        "disable_cloud_clipboard", "Disable Cloud Clipboard & Cross-Device Sync",
        "Disables clipboard history and prevents clipboard items from syncing across Microsoft accounts.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_cloud_clipboard)
    },
    {
        "disable_ink_typing_telemetry", "Disable Typing, Inking & Speech Telemetry",
        "Turns off implicit text/ink data harvesting, contact harvesting, and online speech recognition reporting.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        false, false, false, TWEAK_OPS(op_ink_typing_telemetry)
    },
    {
        "disable_location_tracking", "Disable Location Tracking & Find My Device",
        "Blocks Windows location services, location scripting, and Find My Device reporting via policy.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_ADVANCED,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_location_tracking)
    },
    {
        "disable_feedback_prompts", "Disable Windows Feedback Prompts",
        "Sets Windows feedback notification frequency to Never.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        false, false, false, TWEAK_OPS(op_feedback_prompts)
    },
    {
        "disable_bing_search", "Disable Web Search & History in Start Menu",
        "Keeps Start Menu search strictly local by disabling Bing web results, suggestions, and device search history.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        false, true, false, TWEAK_OPS(op_bing_search)
    },
    {
        "disable_edge_telemetry", "Disable Microsoft Edge Telemetry & Promos",
        "Disables Edge metrics reporting, personalization, feedback, spotlight promos, and default-browser nags.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_edge_telemetry)
    },
    {
        "hide_edge_first_run", "Hide Edge First Run Experience",
        "Suppresses the Microsoft Edge welcome wizard, sign-in prompts, and first-launch setup splash screen via Edge policy.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_edge_first_run)
    },
    {
        "disable_chrome_telemetry", "Disable Google Chrome Telemetry & Reporter",
        "Disables Chrome metrics reporting, feedback prompts, and the Chrome Software Reporter background scanner.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_chrome_telemetry)
    },
    {
        "disable_firefox_telemetry", "Disable Mozilla Firefox Telemetry",
        "Turns off Firefox telemetry and the background Default Browser Agent via Mozilla enterprise policy.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_firefox_telemetry)
    },
    {
        "disable_vs_telemetry", "Disable Visual Studio Telemetry",
        "Disables Visual Studio telemetry opt-in, SQM reporting, and feedback screenshot/email dialogs.",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_vs_telemetry)
    },
    {
        "disable_nvidia_telemetry", "Disable NVIDIA Telemetry Container Service",
        "Stops and disables NvTelemetryContainer if an NVIDIA driver is installed (safe no-op on AMD/Intel GPUs).",
        TWEAK_CAT_PRIVACY, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_nvidia_telemetry)
    },

    /* ================= AI Features ================= */
    {
        "disable_copilot", "Disable Windows Copilot & \"Ask Copilot\"",
        "Turns off Windows Copilot policies (HKCU & HKLM), hides taskbar pin/nudges, and blocks the \"Ask Copilot\" context menu.",
        TWEAK_CAT_AI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        true, true, false, TWEAK_OPS(op_copilot)
    },
    {
        "disable_recall", "Disable Windows Recall & Click to Do",
        "Disables AI snapshot saving, Recall enablement, AI data analysis, Recall pin, and Click to Do policies.",
        TWEAK_CAT_AI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_recall)
    },
    {
        "disable_ai_svc", "Stop Windows AI Fabric Service Auto-Start",
        "Sets Windows AI Fabric Service (WSAIFabricSvc) startup to Manual instead of Automatic (safe no-op if absent).",
        TWEAK_CAT_AI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_ai_svc)
    },
    {
        "disable_edge_ai", "Disable Edge AI & Copilot Sidebar",
        "Disables Microsoft Edge Copilot sidebar, Bing Chat on New Tab, AI history search, Compose inline, and AI themes.",
        TWEAK_CAT_AI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_edge_ai)
    },
    {
        "disable_paint_ai", "Disable Paint AI Features",
        "Disables Cocreator, Generative Fill, Image Creator, Generative Erase, and Remove Background in Windows Paint.",
        TWEAK_CAT_AI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_paint_ai)
    },
    {
        "disable_notepad_ai", "Disable Notepad AI Features",
        "Disables Rewrite / Copilot AI features inside Windows 11 Notepad via WindowsNotepad policy.",
        TWEAK_CAT_AI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_notepad_ai)
    },

    /* ================= UI & Explorer ================= */
    {
        "show_file_extensions", "Show File Extensions",
        "Always display file name extensions (.exe, .txt, .json) in File Explorer.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_GAMING | TWEAK_PRESET_MINIMAL,
        false, false, false, TWEAK_OPS(op_show_file_ext)
    },
    {
        "show_hidden_files", "Show Hidden Files & Folders",
        "Makes hidden files and system directories visible in File Explorer.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        0,
        false, false, false, TWEAK_OPS(op_show_hidden)
    },
    {
        "explorer_open_this_pc", "Open File Explorer to \"This PC\"",
        "Opens new Explorer windows directly to drives and folders instead of Home / Quick Access.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED,
        false, false, false, TWEAK_OPS(op_explorer_this_pc)
    },
    {
        "explorer_compact_mode", "Enable Compact Mode in Explorer (Win11)",
        "Tightens row spacing and padding in Windows 11 File Explorer lists so more files fit on screen.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        0,
        false, false, false, TWEAK_OPS(op_explorer_compact)
    },
    {
        "disable_quick_access_history", "Hide Recent Files & Enable Detailed File Copy",
        "Hides Quick Access recent/frequent files and OneDrive ads, and always expands the file copy speed graph.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        false, false, false, TWEAK_OPS(op_quick_access_history)
    },
    {
        "classic_context_menu", "Classic Full Context Menu (Win11)",
        "Restores the full right-click menu in Windows 11 without clicking \"Show more options\".",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED,
        false, true, false, TWEAK_OPS(op_classic_context_menu)
    },
    {
        "remove_cast_to_device", "Remove \"Cast to Device\" Context Menu",
        "Removes the Miracast \"Cast to Device\" shell extension entry when right-clicking media files.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        0,
        true, true, false, TWEAK_OPS(op_remove_cast_to_device)
    },
    {
        "hide_taskbar_search", "Hide Taskbar Search Box",
        "Frees taskbar space by hiding the Search bar (Win key still opens Search instantly).",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_MINIMAL,
        false, false, false, TWEAK_OPS(op_hide_taskbar_search)
    },
    {
        "hide_task_view", "Hide Task View Button",
        "Removes the Task View button from the taskbar (Win+Tab still works).",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_MINIMAL,
        false, false, false, TWEAK_OPS(op_hide_task_view)
    },
    {
        "hide_taskbar_widgets", "Hide Taskbar Widgets",
        "Removes the MSN news/weather Widgets icon from the taskbar.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL,
        false, false, false, TWEAK_OPS(op_hide_widgets)
    },
    {
        "hide_taskbar_chat", "Hide Taskbar Chat / Meet Now",
        "Hides the Microsoft Teams Chat icon (Win11) and Meet Now icon (Win10) from the taskbar.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL,
        false, false, false, TWEAK_OPS(op_hide_taskbar_chat)
    },
    {
        "taskbar_align_left", "Align Taskbar Left (Win11)",
        "Moves Start and taskbar icons from center to the classic left edge.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        0,
        false, false, false, TWEAK_OPS(op_taskbar_left)
    },
    {
        "taskbar_end_task", "Enable \"End Task\" on Taskbar",
        "Adds an instant End Task option when right-clicking running apps on the Windows 11 taskbar.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING,
        false, false, false, TWEAK_OPS(op_taskbar_end_task)
    },
    {
        "show_all_tray_icons", "Always Show Taskbar Tray Icons",
        "Keeps all system tray icons visible on the taskbar instead of auto-hiding them in the overflow chevron (Win10 & Win11).",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        0,
        false, true, false, TWEAK_OPS(op_show_all_tray_icons)
    },
    {
        "disable_snap_assist", "Disable Snap Assist Suggestions & Flyout",
        "Disables Snap Assist window suggestions and the Maximize-button snap layout flyout.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        0,
        false, false, false, TWEAK_OPS(op_disable_snap_assist)
    },
    {
        "disable_aero_shake", "Disable Aero Shake (Shake to Minimize)",
        "Prevents shaking a dragged window from accidentally minimizing every other open window.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED,
        false, false, false, TWEAK_OPS(op_disable_aero_shake)
    },
    {
        "enable_verbose_login", "Enable Detailed Boot & Sign-in Status",
        "Shows exact Windows services and update phases during startup, sign-in, and shutdown screens.",
        TWEAK_CAT_UI, TWEAK_RISK_SAFE,
        0,
        true, false, false, TWEAK_OPS(op_verbose_login)
    },

    /* ================= Performance & System ================= */
    {
        "reduce_menu_delay", "Reduce Menu Show & Hover Delay",
        "Lowers Windows submenu pop-out and hover delays from 400ms to 20ms for snappier UI response.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING,
        false, false, false, TWEAK_OPS(op_menu_delay)
    },
    {
        "faster_app_shutdown", "Faster App & Service Shutdown Timeouts",
        "Reduces wait-to-kill timeouts for hung apps (1s) and services (2s) so Windows shuts down faster.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING,
        true, false, false, TWEAK_OPS(op_faster_shutdown)
    },
    {
        "disable_startup_delay", "Disable Startup App Delay",
        "Removes the artificial delay Windows adds before launching desktop startup apps at sign-in.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING,
        false, false, false, TWEAK_OPS(op_startup_delay)
    },
    {
        "disable_bg_apps", "Disable Background Store Apps",
        "Stops UWP / Store apps from consuming CPU and RAM while minimized or unused.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_SAFE,
        TWEAK_PRESET_GAMING | TWEAK_PRESET_MINIMAL,
        false, false, false, TWEAK_OPS(op_bg_apps)
    },
    {
        "disable_transparency", "Disable Transparency Effects",
        "Turns off Acrylic/Mica translucency effects to save GPU overhead on laptops or older PCs.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_SAFE,
        TWEAK_PRESET_MINIMAL,
        false, false, false, TWEAK_OPS(op_disable_transparency)
    },
    {
        "enable_long_paths", "Enable Win32 Long File Paths (>260 chars)",
        "Removes the legacy 260-character MAX_PATH limit for modern apps, Git repos, and build tools.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED,
        true, false, false, TWEAK_OPS(op_enable_long_paths)
    },
    {
        "disable_ntfs_timestamp", "Disable NTFS Last-Access Timestamp",
        "Stops NTFS from writing a timestamp update on every file read, reducing background SSD/HDD writes.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING,
        true, false, true, TWEAK_OPS(op_ntfs_timestamp)
    },
    {
        "enable_periodic_reg_backup", "Enable Automatic Periodic Registry Backups",
        "Re-enables Windows' built-in automatic RegBack task (disabled by default since Windows 10 1803).",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED,
        true, false, false, TWEAK_OPS(op_periodic_reg_backup)
    },
    {
        "high_perf_power_plan", "High Performance Power Plan",
        "Activates the Windows High Performance power scheme (reverts to Balanced).",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_ADVANCED,
        TWEAK_PRESET_GAMING,
        false, false, false, TWEAK_OPS(op_high_perf_power)
    },
    {
        "disable_hibernation", "Disable Hibernation (Free hiberfil.sys)",
        "Disables Windows hibernation and deletes hiberfil.sys to reclaim several GB of SSD space.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_ADVANCED,
        0,
        true, false, false, TWEAK_OPS(op_disable_hibernate)
    },
    {
        "disable_superfetch", "Disable SysMain (Superfetch) Service",
        "Stops SysMain from preloading apps into RAM — helpful if background disk usage spikes on HDDs.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_ADVANCED,
        0,
        true, false, false, TWEAK_OPS(op_disable_superfetch)
    },
    {
        "disable_search_indexing", "Disable Windows Search Indexing Service",
        "Stops WSearch background disk indexing (note: Start/Explorer file content search becomes slower).",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_ADVANCED,
        0,
        true, false, false, TWEAK_OPS(op_disable_search_indexing)
    },
    {
        "enable_utc_time", "Enable Hardware Clock UTC Time (Dual-Boot)",
        "Makes Windows interpret the motherboard RTC clock as UTC so Windows + Linux dual-boot clocks stay synced.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_ADVANCED,
        0,
        true, false, true, TWEAK_OPS(op_utc_time)
    },
    {
        "disable_modern_standby", "Disable Modern Standby (Restore S3 Sleep)",
        "Sets PlatformAoAcOverride=0 to disable S0 Low Power Idle on laptops that overheat or drain battery in sleep.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_ADVANCED,
        0,
        true, false, true, TWEAK_OPS(op_disable_modern_standby)
    },
    {
        "disable_print_spooler", "Set Print Spooler to Manual (No Printer)",
        "Stops the Print Spooler service and sets startup to Manual to reduce idle RAM and attack surface.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_ADVANCED,
        0,
        true, false, false, TWEAK_OPS(op_disable_print_spooler)
    },
    {
        "disable_fax_service", "Disable Legacy Fax Service",
        "Stops and disables the unused Windows Fax background service.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED,
        true, false, false, TWEAK_OPS(op_disable_fax_service)
    },
    {
        "disable_edge_startup_boost", "Disable Edge Startup Boost & Background Mode",
        "Stops Microsoft Edge from pre-launching at sign-in and from staying resident in the background after closing all windows.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING | TWEAK_PRESET_MINIMAL,
        true, false, false, TWEAK_OPS(op_edge_startup_boost)
    },
    {
        "allow_powershell_scripts", "Allow PowerShell Script Execution (RemoteSigned)",
        "Sets the machine-wide PowerShell execution policy to RemoteSigned so local .ps1 scripts can run while downloaded scripts still require a signature.",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_ADVANCED,
        TWEAK_PRESET_RECOMMENDED,
        true, false, false, TWEAK_OPS(op_powershell_scripts)
    },
    {
        "disable_uac", "Disable User Account Control (UAC)",
        "Disables UAC elevation prompts and Admin Approval Mode (reduces security; may affect Store/UWP apps and Windows Hello; reboot required).",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_ADVANCED,
        TWEAK_PRESET_RECOMMENDED,
        true, false, true, TWEAK_OPS(op_disable_uac)
    },
    {
        "disable_smartscreen", "Disable SmartScreen in Windows & Edge",
        "Turns off Microsoft Defender SmartScreen app/file checks, Store web evaluation, and Edge SmartScreen/PUA filtering (reduces download protection).",
        TWEAK_CAT_PERFORMANCE, TWEAK_RISK_ADVANCED,
        TWEAK_PRESET_RECOMMENDED,
        true, false, false, TWEAK_OPS(op_disable_smartscreen)
    },

    /* ================= Gaming & Input ================= */
    {
        "enable_game_mode", "Enable Windows Game Mode",
        "Prioritizes active games and suspends background Windows Update restarts while gaming.",
        TWEAK_CAT_GAMING, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING,
        false, false, false, TWEAK_OPS(op_game_mode)
    },
    {
        "mmcss_gaming_priority", "Optimize MMCSS Gaming & GPU Scheduling",
        "Lowers SystemResponsiveness reservation and raises MMCSS Games GPU/CPU/IO priority to High.",
        TWEAK_CAT_GAMING, TWEAK_RISK_SAFE,
        TWEAK_PRESET_GAMING,
        true, false, true, TWEAK_OPS(op_mmcss_gaming)
    },
    {
        "disable_gamedvr_capture", "Disable Background Game DVR Recording",
        "Turns off background Xbox Game DVR video capture overhead while keeping Game Bar installed.",
        TWEAK_CAT_GAMING, TWEAK_RISK_SAFE,
        TWEAK_PRESET_GAMING,
        true, false, false, TWEAK_OPS(op_disable_gamedvr_capture)
    },
    {
        "optimize_fullscreen_fse", "Optimize Fullscreen Exclusivity (FSE)",
        "Sets GameDVR_FSEBehaviorMode=2 to avoid unwanted fullscreen optimization overhead in competitive games.",
        TWEAK_CAT_GAMING, TWEAK_RISK_SAFE,
        TWEAK_PRESET_GAMING,
        false, false, false, TWEAK_OPS(op_optimize_fse)
    },
    {
        "disable_mouse_accel", "Disable Mouse Acceleration",
        "Turns off \"Enhance pointer precision\" for consistent 1:1 mouse movement (re-login to apply).",
        TWEAK_CAT_GAMING, TWEAK_RISK_SAFE,
        TWEAK_PRESET_GAMING,
        false, false, false, TWEAK_OPS(op_mouse_accel)
    },
    {
        "disable_sticky_keys", "Disable Sticky, Filter & Toggle Keys Popups",
        "Stops rapid Shift/Caps/NumLock presses in games from popping up Windows Accessibility dialogs.",
        TWEAK_CAT_GAMING, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING,
        false, false, false, TWEAK_OPS(op_sticky_keys)
    },
    {
        "disable_gamebar_tips", "Disable Game Bar Popups & Tips",
        "Suppresses \"Press Win+G to open Game Bar\" startup banners when launching games.",
        TWEAK_CAT_GAMING, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING,
        false, false, false, TWEAK_OPS(op_gamebar_tips)
    },
    {
        "enable_hags", "Hardware-Accelerated GPU Scheduling",
        "Allows supported GPUs to manage their own video memory queue for lower latency.",
        TWEAK_CAT_GAMING, TWEAK_RISK_ADVANCED,
        TWEAK_PRESET_GAMING,
        true, false, true, TWEAK_OPS(op_hags)
    },
    {
        "disable_vbs", "Disable Virtualization-Based Security (VBS)",
        "Can boost gaming FPS on older CPUs by disabling kernel virtualization overhead (reduces kernel isolation).",
        TWEAK_CAT_GAMING, TWEAK_RISK_ADVANCED,
        0,
        true, false, true, TWEAK_OPS(op_disable_vbs)
    },

    /* ================= Network & Updates ================= */
    {
        "disable_delivery_opt_p2p", "Disable Windows Update P2P Uploads",
        "Restricts Windows Delivery Optimization to HTTP only so PCs don't upload updates to peers.",
        TWEAK_CAT_NETWORK, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_GAMING | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_delivery_opt_p2p)
    },
    {
        "no_auto_reboot_logged_on", "Prevent Forced Update Reboots",
        "Stops Windows Update from automatically restarting while a user is signed in.",
        TWEAK_CAT_NETWORK, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED,
        true, false, false, TWEAK_OPS(op_no_auto_reboot)
    },
    {
        "exclude_drivers_wu", "Exclude Hardware Drivers from Windows Update",
        "Stops Windows Update from overwriting working GPU, audio, or chipset drivers with older WHQL versions.",
        TWEAK_CAT_NETWORK, TWEAK_RISK_SAFE,
        0,
        true, false, false, TWEAK_OPS(op_exclude_drivers_wu)
    },
    {
        "disable_store_auto_updates", "Disable Store Auto-Updates & Silent Installs",
        "Stops Microsoft Store from silently installing promoted apps or auto-updating apps in the background.",
        TWEAK_CAT_NETWORK, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_PRIVACY,
        true, false, false, TWEAK_OPS(op_store_auto_updates)
    },
    {
        "disable_auto_updates_notify", "Notify Only for Windows Updates (No Auto-Download)",
        "Changes Windows Update policy to notify you before downloading or installing updates.",
        TWEAK_CAT_NETWORK, TWEAK_RISK_ADVANCED,
        0,
        true, false, false, TWEAK_OPS(op_auto_updates_notify)
    },
    {
        "disable_network_throttling", "Disable Multimedia Network Throttling & QoS Cap",
        "Sets NetworkThrottlingIndex=0xFFFFFFFF and removes the 20% QoS NonBestEffortLimit bandwidth reserve.",
        TWEAK_CAT_NETWORK, TWEAK_RISK_ADVANCED,
        TWEAK_PRESET_GAMING,
        true, false, true, TWEAK_OPS(op_network_throttling)
    },
    {
        "disable_smbv1", "Disable Legacy SMBv1 Protocol (Security)",
        "Disables the deprecated SMBv1 client/server protocol to harden against legacy network exploits.",
        TWEAK_CAT_NETWORK, TWEAK_RISK_SAFE,
        TWEAK_PRESET_RECOMMENDED,
        true, false, true, TWEAK_OPS(op_disable_smbv1)
    },
    {
        "enable_rdp", "Enable Remote Desktop (RDP)",
        "Allows incoming Remote Desktop connections and enables the Windows Firewall Remote Desktop rule group (requires Pro/Enterprise/Education).",
        TWEAK_CAT_NETWORK, TWEAK_RISK_ADVANCED,
        TWEAK_PRESET_RECOMMENDED,
        true, false, true, TWEAK_OPS(op_enable_rdp)
    },
};

static const tweak_sched_task k_telemetry_tasks[] = {
    { "\\Microsoft\\Windows\\Application Experience\\", "Microsoft Compatibility Appraiser" },
    { "\\Microsoft\\Windows\\Application Experience\\", "Microsoft Compatibility Appraiser Exp" },
    { "\\Microsoft\\Windows\\Application Experience\\", "ProgramDataUpdater" },
    { "\\Microsoft\\Windows\\Application Experience\\", "StartupAppTask" },
    { "\\Microsoft\\Windows\\Customer Experience Improvement Program\\", "Consolidator" },
    { "\\Microsoft\\Windows\\Customer Experience Improvement Program\\", "UsbCeip" },
    { "\\Microsoft\\Windows\\DiskDiagnostic\\", "Microsoft-Windows-DiskDiagnosticDataCollector" },
    { "\\Microsoft\\Windows\\Autochk\\", "Proxy" },
};

size_t tweak_telemetry_task_count(void) {
    return sizeof k_telemetry_tasks / sizeof k_telemetry_tasks[0];
}

const tweak_sched_task *tweak_telemetry_task_get(size_t index) {
    if (index >= tweak_telemetry_task_count()) return NULL;
    return &k_telemetry_tasks[index];
}

size_t tweak_catalog_count(void) {
    return sizeof k_tweaks / sizeof k_tweaks[0];
}

const tweak_def *tweak_catalog_get(size_t index) {
    if (index >= tweak_catalog_count()) return NULL;
    return &k_tweaks[index];
}

int tweak_catalog_find(const char *id) {
    if (!id || !id[0]) return -1;
    size_t n = tweak_catalog_count();
    for (size_t i = 0; i < n; ++i) {
        if (tweak_str_eq_ci(k_tweaks[i].id, id)) return (int)i;
    }
    /* Backward-compatible alias for older WinKit tweak profiles/backups */
    if (tweak_str_eq_ci(id, "hide_copilot_button")) {
        return tweak_catalog_find("disable_copilot");
    }
    return -1;
}

const char *tweak_category_label(tweak_category cat) {
    switch (cat) {
    case TWEAK_CAT_PRIVACY:     return "Privacy";
    case TWEAK_CAT_AI:          return "AI";
    case TWEAK_CAT_UI:          return "UI & Explorer";
    case TWEAK_CAT_PERFORMANCE: return "Performance";
    case TWEAK_CAT_GAMING:      return "Gaming";
    case TWEAK_CAT_NETWORK:     return "Network & Updates";
    default:                    return "System";
    }
}

const char *tweak_category_icon(tweak_category cat) {
    switch (cat) {
    case TWEAK_CAT_PRIVACY:     return CUI_ICON_SHIELD;
    case TWEAK_CAT_AI:          return CUI_ICON_SPARKLES;
    case TWEAK_CAT_UI:          return CUI_ICON_LAYOUT_DASHBOARD;
    case TWEAK_CAT_PERFORMANCE: return CUI_ICON_ZAP;
    case TWEAK_CAT_GAMING:      return CUI_ICON_ROCKET;
    case TWEAK_CAT_NETWORK:     return CUI_ICON_WIFI;
    default:                    return CUI_ICON_SLIDERS_HORIZONTAL;
    }
}

const char *tweak_risk_label(tweak_risk risk) {
    return risk == TWEAK_RISK_ADVANCED ? "Advanced" : "Safe";
}

const char *tweak_hive_label(tweak_reg_hive hive) {
    return hive == TWEAK_HIVE_HKLM ? "HKLM" : "HKCU";
}

const char *tweak_state_label(tweak_state st) {
    switch (st) {
    case TWEAK_STATE_APPLIED: return "Applied";
    case TWEAK_STATE_DEFAULT: return "Default";
    case TWEAK_STATE_PARTIAL: return "Partial";
    default:                  return "Unknown";
    }
}

bool tweak_str_eq_ci(const char *a, const char *b) {
    return winkit_str_eq_ci(a, b);
}

bool tweak_str_contains_ci(const char *text, const char *query) {
    return winkit_str_contains_ci(text, query);
}

tweak_state tweak_eval_state(size_t matched_ops, size_t total_ops) {
    if (total_ops == 0) return TWEAK_STATE_UNKNOWN;
    if (matched_ops == 0) return TWEAK_STATE_DEFAULT;
    if (matched_ops >= total_ops) return TWEAK_STATE_APPLIED;
    return TWEAK_STATE_PARTIAL;
}

static const char *service_start_label(uint32_t start) {
    switch (start) {
    case 2:  return "Automatic (2)";
    case 3:  return "Manual (3)";
    case 4:  return "Disabled (4)";
    default: return "Custom";
    }
}

void tweak_format_op_summary(const tweak_op *op, bool for_apply, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!op) return;

    if (op->kind == TWEAK_OP_SERVICE_START) {
        uint32_t v = for_apply ? op->apply_dword : op->revert_dword;
        snprintf(out, cap, "Service \"%s\" -> Start = %s%s",
                 op->subkey, service_start_label(v),
                 (for_apply && v >= 3) ? " + Stop" : ((!for_apply && v == 2) ? " + Start" : ""));
        return;
    }
    if (op->kind == TWEAK_OP_POWER_HIGH_PERF) {
        snprintf(out, cap, "powercfg /setactive %s",
                 for_apply ? (op->apply_sz ? op->apply_sz : "High Performance")
                           : (op->revert_sz ? op->revert_sz : "Balanced"));
        return;
    }
    if (op->kind == TWEAK_OP_HIBERNATE_OFF) {
        snprintf(out, cap, "%s",
                 for_apply ? (op->apply_sz ? op->apply_sz : "powercfg /hibernate off")
                           : (op->revert_sz ? op->revert_sz : "powercfg /hibernate on"));
        return;
    }
    if (op->kind == TWEAK_OP_FSUTIL_LAST_ACCESS) {
        snprintf(out, cap, "%s",
                 for_apply ? (op->apply_sz ? op->apply_sz : "fsutil behavior set disablelastaccess 1")
                           : (op->revert_sz ? op->revert_sz : "fsutil behavior set disablelastaccess 2"));
        return;
    }
    if (op->kind == TWEAK_OP_TELEMETRY_TASKS) {
        snprintf(out, cap, "%s",
                 for_apply ? (op->apply_sz ? op->apply_sz : "Disable 8 Windows telemetry scheduled tasks")
                           : (op->revert_sz ? op->revert_sz : "Enable 8 Windows telemetry scheduled tasks"));
        return;
    }
    if (op->kind == TWEAK_OP_REG_SUBKEYS_DWORD) {
        uint32_t v = for_apply ? op->apply_dword : op->revert_dword;
        snprintf(out, cap, "%s\\%s\\*\\%s = %u (DWORD, all subkeys)",
                 tweak_hive_label(op->hive), op->subkey, op->value_name, (unsigned)v);
        return;
    }
    if (op->kind == TWEAK_OP_FIREWALL_RULE_GROUP) {
        bool enable = for_apply ? (op->apply_dword != 0) : (op->revert_dword != 0);
        if (op->value_name && op->value_name[0]) {
            snprintf(out, cap, "Firewall rule group \"%s\" (%s) -> %s",
                     op->value_name, op->subkey, enable ? "Enable" : "Disable");
        } else {
            snprintf(out, cap, "Firewall rule group \"%s\" -> %s",
                     op->subkey, enable ? "Enable" : "Disable");
        }
        return;
    }
    if (op->kind == TWEAK_OP_REG_KEY_DEFAULT_EMPTY) {
        if (for_apply) {
            snprintf(out, cap, "%s\\%s\\(Default) = \"\"",
                     tweak_hive_label(op->hive), op->subkey);
        } else {
            snprintf(out, cap, "Delete key %s\\%s",
                     tweak_hive_label(op->hive), op->subkey);
        }
        return;
    }
    if (!for_apply && !op->has_revert_value) {
        snprintf(out, cap, "Delete %s\\%s\\%s",
                 tweak_hive_label(op->hive), op->subkey, op->value_name);
        return;
    }
    if (op->kind == TWEAK_OP_REG_DWORD) {
        uint32_t v = for_apply ? op->apply_dword : op->revert_dword;
        if (v == 0xFFFFFFFFu) {
            snprintf(out, cap, "%s\\%s\\%s = 0xFFFFFFFF (DWORD)",
                     tweak_hive_label(op->hive), op->subkey, op->value_name);
        } else {
            snprintf(out, cap, "%s\\%s\\%s = %u (DWORD)",
                     tweak_hive_label(op->hive), op->subkey, op->value_name, (unsigned)v);
        }
    } else {
        const char *v = for_apply ? (op->apply_sz ? op->apply_sz : "")
                                  : (op->revert_sz ? op->revert_sz : "");
        snprintf(out, cap, "%s\\%s\\%s = \"%s\" (SZ)",
                 tweak_hive_label(op->hive), op->subkey, op->value_name, v);
    }
}

/* ---------------- Profile JSON Export / Import ---------------- */

char *tweak_profile_to_json(const bool *desired, size_t count) {
    if (!desired) return NULL;
    size_t n = tweak_catalog_count();
    if (count < n) n = count;

    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_int(doc, root, "schema_version", 1);
    yyjson_mut_val *tweaks_obj = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_val(doc, root, "tweaks", tweaks_obj);

    for (size_t i = 0; i < n; ++i) {
        const tweak_def *def = tweak_catalog_get(i);
        if (def) {
            yyjson_mut_obj_add_bool(doc, tweaks_obj, def->id, desired[i]);
        }
    }

    char *out = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, NULL);
    yyjson_mut_doc_free(doc);
    return out;
}

bool tweak_profile_from_json(const char *json, bool *desired_out, size_t count, size_t *matched_out) {
    if (matched_out) *matched_out = 0;
    if (!json || !desired_out || count == 0) return false;

    const unsigned char *u = (const unsigned char *)json;
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) json += 3;

    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *tweaks_obj = yyjson_is_obj(root) ? yyjson_obj_get(root, "tweaks") : NULL;
    if (!yyjson_is_obj(tweaks_obj)) {
        yyjson_doc_free(doc);
        return false;
    }

    size_t matched = 0;
    size_t idx = 0, max = 0;
    yyjson_val *k = NULL, *v = NULL;
    yyjson_obj_foreach(tweaks_obj, idx, max, k, v) {
        if (!yyjson_is_str(k) || !yyjson_is_bool(v)) continue;
        int ti = tweak_catalog_find(yyjson_get_str(k));
        if (ti >= 0 && (size_t)ti < count) {
            desired_out[ti] = yyjson_get_bool(v);
            matched++;
        }
    }

    yyjson_doc_free(doc);
    if (matched_out) *matched_out = matched;
    return matched > 0;
}
