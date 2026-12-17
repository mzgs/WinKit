#include "bloat_model.h"
#include <yyjson.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Dynamic list helpers ---------------- */

void bloat_app_list_init(bloat_app_list *list) {
    if (!list) return;
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

void bloat_app_list_free(bloat_app_list *list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

bool bloat_app_list_push(bloat_app_list *list, const bloat_app *item) {
    if (!list || !item) return false;
    if (list->count >= list->cap) {
        size_t next = list->cap ? list->cap * 2 : 64;
        bloat_app *grown = realloc(list->items, next * sizeof(bloat_app));
        if (!grown) return false;
        list->items = grown;
        list->cap = next;
    }
    list->items[list->count++] = *item;
    return true;
}

bool bloat_app_list_copy(bloat_app_list *dst, const bloat_app_list *src) {
    if (!dst || !src) return false;
    bloat_app_list_free(dst);
    if (src->count == 0) return true;
    dst->items = malloc(src->count * sizeof(bloat_app));
    if (!dst->items) return false;
    memcpy(dst->items, src->items, src->count * sizeof(bloat_app));
    dst->count = src->count;
    dst->cap = src->count;
    return true;
}

void bloat_feature_list_init(bloat_feature_list *list) {
    if (!list) return;
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

void bloat_feature_list_free(bloat_feature_list *list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

bool bloat_feature_list_push(bloat_feature_list *list, const bloat_feature *item) {
    if (!list || !item) return false;
    if (list->count >= list->cap) {
        size_t next = list->cap ? list->cap * 2 : 32;
        bloat_feature *grown = realloc(list->items, next * sizeof(bloat_feature));
        if (!grown) return false;
        list->items = grown;
        list->cap = next;
    }
    list->items[list->count++] = *item;
    return true;
}

bool bloat_feature_list_copy(bloat_feature_list *dst, const bloat_feature_list *src) {
    if (!dst || !src) return false;
    bloat_feature_list_free(dst);
    if (src->count == 0) return true;
    dst->items = malloc(src->count * sizeof(bloat_feature));
    if (!dst->items) return false;
    memcpy(dst->items, src->items, src->count * sizeof(bloat_feature));
    dst->count = src->count;
    dst->cap = src->count;
    return true;
}

void bloat_startup_list_init(bloat_startup_list *list) {
    if (!list) return;
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

void bloat_startup_list_free(bloat_startup_list *list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

bool bloat_startup_list_push(bloat_startup_list *list, const bloat_startup *item) {
    if (!list || !item) return false;
    if (list->count >= list->cap) {
        size_t next = list->cap ? list->cap * 2 : 32;
        bloat_startup *grown = realloc(list->items, next * sizeof(bloat_startup));
        if (!grown) return false;
        list->items = grown;
        list->cap = next;
    }
    list->items[list->count++] = *item;
    return true;
}

bool bloat_startup_list_copy(bloat_startup_list *dst, const bloat_startup_list *src) {
    if (!dst || !src) return false;
    bloat_startup_list_free(dst);
    if (src->count == 0) return true;
    dst->items = malloc(src->count * sizeof(bloat_startup));
    if (!dst->items) return false;
    memcpy(dst->items, src->items, src->count * sizeof(bloat_startup));
    dst->count = src->count;
    dst->cap = src->count;
    return true;
}

/* ---------------- String & safety helpers ---------------- */

const char *bloat_tier_label(bloat_tier tier) {
    switch (tier) {
    case BLOAT_TIER_RECOMMENDED: return "Bloatware";
    case BLOAT_TIER_OPTIONAL:    return "Optional";
    case BLOAT_TIER_CAUTION:     return "Caution";
    case BLOAT_TIER_PROTECTED:   return "Protected";
    default:                     return "Optional";
    }
}

bool bloat_str_eq_ci(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool bloat_str_contains_ci(const char *text, const char *query) {
    if (!query || !query[0]) return true;
    if (!text || !text[0]) return false;
    for (; *text; ++text) {
        const char *a = text;
        const char *b = query;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
            ++a;
            ++b;
        }
        if (!*b) return true;
    }
    return false;
}

static bool str_starts_with_ci(const char *text, const char *prefix) {
    if (!text || !prefix) return false;
    while (*prefix) {
        if (!*text || tolower((unsigned char)*text) != tolower((unsigned char)*prefix)) return false;
        ++text;
        ++prefix;
    }
    return true;
}

bool bloat_is_safe_identifier(const char *id) {
    if (!id || !id[0]) return false;
    size_t len = 0;
    for (const char *p = id; *p; ++p, ++len) {
        unsigned char c = (unsigned char)*p;
        bool ok = isalnum(c) || c == '.' || c == '_' || c == '-' || c == '~' || c == '+';
        if (!ok) return false;
    }
    return len > 0 && len < 220;
}

void bloat_clean_publisher(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw || !raw[0]) return;

    const char *cn = strstr(raw, "CN=");
    const char *org = strstr(raw, "O=");
    const char *src = cn ? (cn + 3) : (org ? (org + 2) : raw);
    if (*src == '"') ++src;

    size_t i = 0;
    while (src[i] && src[i] != ',' && src[i] != '"' && i + 1 < cap) {
        out[i] = src[i];
        ++i;
    }
    while (i > 0 && isspace((unsigned char)out[i - 1])) --i;
    out[i] = '\0';
}

/* ---------------- Curated Bloat Catalog (informed by Raphire/Win11Debloat) ---------------- */

typedef struct {
    const char *match; /* Exact package name or prefix ending with '*' */
    const char *display_name;
    const char *category;
    const char *description;
    const char *reinstall;
    bloat_tier tier;
    bloat_removal_method method;
    uint32_t presets;
} bloat_catalog_entry;

static const bloat_catalog_entry k_app_catalog[] = {
    /* --- Safe / SelectedByDefault Microsoft Bloatware --- */
    { "Clipchamp.Clipchamp", "Microsoft Clipchamp", "Media & Utilities",
      "Create and edit videos with trimming, captions, and audio.", "Microsoft Store: Clipchamp",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.3DBuilder", "3D Builder", "Media & Utilities",
      "Basic 3D modeling software (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.549981C3F5F10", "Cortana", "Utilities",
      "Microsoft Cortana voice assistant (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.BingFinance", "MSN Money", "News & Bing",
      "Finance news and stock tracking app from Microsoft.", "Microsoft Store: MSN Money",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.BingFoodAndDrink", "MSN Food & Drink", "News & Bing",
      "Recipes and food news (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.BingHealthAndFitness", "MSN Health & Fitness", "News & Bing",
      "Health and fitness tracking/news (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.BingNews", "Microsoft News", "News & Bing",
      "Personalized news feeds and breaking-news alerts.", "Microsoft Store: Microsoft News",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.BingSports", "MSN Sports", "News & Bing",
      "Sports news and scores (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.BingTranslator", "Microsoft Translator", "News & Bing",
      "Translation app from Microsoft (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.BingTravel", "MSN Travel", "News & Bing",
      "Travel planning and news (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.BingWeather", "MSN Weather", "News & Bing",
      "Weather forecast app from Microsoft.", "Microsoft Store: MSN Weather",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "XP9CXNGPPJ97XX", "Microsoft Copilot", "AI & Search",
      "Preinstalled Microsoft Copilot AI assistant app.", "Microsoft Store: Microsoft Copilot",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_WINGET, BLOAT_PRESET_DEFAULT },
    { "Microsoft.Copilot", "Microsoft Copilot", "AI & Search",
      "Preinstalled Microsoft Copilot AI assistant web app.", "Microsoft Store: Microsoft Copilot",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.Windows.AIHub", "Copilot+ AI Hub", "AI & Search",
      "Explore AI features and apps for Copilot+ PCs.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.PCManager", "Microsoft PC Manager", "Utilities",
      "Microsoft PC Manager system cleanup utility (often preinstalled).", "Microsoft Store: PC Manager",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.MicrosoftPCManager", "Microsoft PC Manager", "Utilities",
      "Microsoft PC Manager system cleanup utility (often preinstalled).", "Microsoft Store: PC Manager",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.Getstarted", "Microsoft Tips", "Utilities",
      "Tips and guides for using Windows features (deprecated).", "Microsoft Store: Tips",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.Messaging", "Operator Messages", "Communication",
      "Receive cellular data-plan SMS on SIM-equipped PCs.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.Microsoft3DViewer", "3D Viewer", "Media & Utilities",
      "Viewer for 3D models (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.MicrosoftJournal", "Microsoft Journal", "Productivity",
      "Handwritten notes and sketching app for digital pens.", "Microsoft Store: Microsoft Journal",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.MicrosoftOfficeHub", "Microsoft 365 Copilot", "Productivity",
      "Microsoft 365 subscription hub and AI wrapper.", "Microsoft Store: Microsoft 365",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.MicrosoftPowerBIForWindows", "Power BI", "Productivity",
      "Business analytics client (discontinued UWP app).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.MicrosoftSolitaireCollection", "Solitaire & Casual Games", "Entertainment",
      "Ad-supported collection of solitaire card games.", "Microsoft Store: Solitaire Collection",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.MicrosoftStickyNotes", "Sticky Notes", "Productivity",
      "Desktop sticky notes synced with Microsoft account.", "Microsoft Store: Sticky Notes",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.MixedReality.Portal", "Mixed Reality Portal", "Entertainment",
      "Portal for Windows Mixed Reality headsets (deprecated).", "Deprecated",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.NetworkSpeedTest", "Network Speed Test", "Utilities",
      "Measure download/upload speeds and latency.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.Office.OneNote", "OneNote for Windows 10", "Productivity",
      "Legacy UWP OneNote app (discontinued).", "Microsoft Store: OneNote",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.Office.Sway", "Microsoft Sway", "Productivity",
      "Interactive presentation and newsletter web app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.OneConnect", "Mobile Plans", "Communication",
      "Choose a cellular data plan on SIM-capable PCs.", "Microsoft Store: Mobile Plans",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.Print3D", "Print 3D", "Media & Utilities",
      "Prepare 3D models for printing (deprecated).", "Deprecated",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.PowerAutomateDesktop", "Power Automate", "Productivity",
      "Preinstalled RPA desktop workflow automation tool.", "Microsoft Store: Power Automate",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.SkypeApp", "Skype", "Communication",
      "Legacy UWP Skype messaging app (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.Todos", "Microsoft To Do", "Productivity",
      "To-do list and task management app.", "Microsoft Store: Microsoft To Do",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.Windows.DevHome", "Dev Home", "Productivity",
      "Developer dashboard and widget host (discontinued).", "winget install Microsoft.DevHome",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.WindowsAlarms", "Clock & Alarms", "Utilities",
      "Alarms, timers, stopwatch, and focus sessions.", "Microsoft Store: Windows Clock",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.WindowsFeedbackHub", "Feedback Hub", "Utilities",
      "App for submitting diagnostic feedback to Microsoft.", "Microsoft Store: Feedback Hub",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.WindowsMaps", "Windows Maps", "Utilities",
      "Maps and navigation app (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.WindowsSoundRecorder", "Sound Recorder", "Media & Utilities",
      "Record and play audio from a microphone.", "Microsoft Store: Sound Recorder",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.XboxApp", "Xbox Console Companion", "Gaming & Xbox",
      "Legacy Xbox Console Companion app (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.ZuneVideo", "Movies & TV", "Media & Utilities",
      "Microsoft Store video player (rentals discontinued).", "Microsoft Store: Movies & TV",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "MicrosoftCorporationII.MicrosoftFamily", "Microsoft Family", "Utilities",
      "Family screen time and parental content filters.", "Microsoft Store: Microsoft Family",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "MicrosoftCorporationII.QuickAssist", "Quick Assist", "Utilities",
      "Remote screen sharing for PC troubleshooting.", "Microsoft Store: Quick Assist",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "MicrosoftTeams", "Microsoft Teams (Old)", "Communication",
      "Legacy consumer Teams / Taskbar Chat client.", "Microsoft Store: Microsoft Teams",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "MSTeams", "Microsoft Teams (New)", "Communication",
      "Preinstalled Microsoft Teams desktop client.", "winget install Microsoft.Teams",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Microsoft.People", "Microsoft People", "Communication",
      "Stores contacts for legacy Mail and Calendar (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.WindowsCommunicationsApps", "Mail and Calendar", "Communication",
      "Legacy Mail and Calendar app suite (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.Wallet", "Microsoft Pay / Wallet", "Utilities",
      "Legacy digital wallet app (deprecated).", "Deprecated",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },

    /* --- Preinstalled 3rd-Party Promos & Games (Win11Debloat Apps.json) --- */
    { "ACGMediaPlayer", "ACG Player", "3rd-Party Promo", "Preinstalled media player promo.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "ActiproSoftwareLLC*", "Actipro Code Writer", "3rd-Party Promo", "Preinstalled Actipro Store app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "AdobeSystemsIncorporated.AdobePhotoshopExpress", "Adobe Photoshop Express", "3rd-Party Promo", "Preinstalled Adobe Express photo promo.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Amazon.com.Amazon", "Amazon Shopping", "3rd-Party Promo", "Preinstalled Amazon shopping app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "AmazonVideo.*", "Amazon Prime Video", "3rd-Party Promo", "Preinstalled Prime Video streaming app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Asphalt8Airborne*", "Asphalt 8: Airborne", "3rd-Party Promo", "Preinstalled promotional racing game.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "AutodeskSketchBook*", "Autodesk SketchBook", "3rd-Party Promo", "Legacy Autodesk drawing app (discontinued).", "Discontinued",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "CaesarsSlotsFreeCasino*", "Caesars Slots Casino", "3rd-Party Promo", "Preinstalled promotional casino game.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "COOKINGFEVER*", "Cooking Fever", "3rd-Party Promo", "Preinstalled promotional game.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "CyberLinkMediaSuiteEssentials*", "CyberLink Media Suite", "3rd-Party Promo", "OEM preinstalled multimedia suite.", "Vendor site",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "DisneyMagicKingdoms*", "Disney Magic Kingdoms", "3rd-Party Promo", "Preinstalled promotional game.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Disney.*", "Disney+", "3rd-Party Promo", "Preinstalled Disney+ streaming stub/app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "DrawboardPDF*", "Drawboard PDF", "3rd-Party Promo", "Preinstalled PDF annotator trial/app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Duolingo-LearnLanguagesforFree*", "Duolingo", "3rd-Party Promo", "Preinstalled language learning promo.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "FACEBOOK.*", "Facebook", "3rd-Party Promo", "Preinstalled Facebook social media app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Facebook.Instagram*", "Instagram", "3rd-Party Promo", "Preinstalled Instagram social media app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "FarmVille2CountryEscape*", "FarmVille 2", "3rd-Party Promo", "Preinstalled promotional game.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Flipboard*", "Flipboard", "3rd-Party Promo", "Preinstalled news aggregator promo.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "HiddenCity*", "Hidden City", "3rd-Party Promo", "Preinstalled promotional puzzle game.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "HULULLC.HULUPLUS*", "Hulu", "3rd-Party Promo", "Preinstalled Hulu streaming app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "iHeartRadio*", "iHeartRadio", "3rd-Party Promo", "Preinstalled radio streaming promo.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "king.com.*", "Candy Crush / King Game", "3rd-Party Promo", "Preinstalled promotional King mobile game.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "LinkedInforWindows*", "LinkedIn", "3rd-Party Promo", "Preinstalled LinkedIn web wrapper.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "MarchofEmpires*", "March of Empires", "3rd-Party Promo", "Preinstalled promotional strategy game.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "4DF9E0F8.Netflix*", "Netflix", "3rd-Party Promo", "Preinstalled Netflix streaming stub/app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "NYTCrossword*", "NYT Crossword", "3rd-Party Promo", "Preinstalled puzzle app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "OneCalendar*", "One Calendar", "3rd-Party Promo", "Preinstalled calendar promo app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "PandoraMediaInc*", "Pandora", "3rd-Party Promo", "Preinstalled Pandora music app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "PhototasticCollage*", "Phototastic Collage", "3rd-Party Promo", "Preinstalled collage promo app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "PicsArt-PhotoStudio*", "Picsart Photo Studio", "3rd-Party Promo", "Preinstalled photo editor promo.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "PolarrPhotoEditor*", "Polarr Photo Editor", "3rd-Party Promo", "Preinstalled photo editor promo.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "flaregamesGmbH.RoyalRevolt*", "Royal Revolt", "3rd-Party Promo", "Preinstalled promotional game.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "Sidia.LiveWallpaper*", "Samsung Live Wallpaper", "3rd-Party Promo", "Preinstalled live wallpaper app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "SlingTV*", "Sling TV", "3rd-Party Promo", "Preinstalled TV streaming app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "SpotifyAB.SpotifyMusic", "Spotify (Store)", "3rd-Party Promo", "Preinstalled Spotify Microsoft Store stub/app.", "winget install Spotify.Spotify",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "BytedancePte.*", "TikTok", "3rd-Party Promo", "Preinstalled TikTok promotional app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "TuneInRadio*", "TuneIn Radio", "3rd-Party Promo", "Preinstalled radio streaming promo.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "WinZipUniversal*", "WinZip Universal", "3rd-Party Promo", "Preinstalled WinZip trial app.", "Microsoft Store",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },
    { "McAfee*", "McAfee Bloatware", "3rd-Party Promo", "OEM preinstalled McAfee trial software.", "Vendor site",
      BLOAT_TIER_RECOMMENDED, BLOAT_METHOD_APPX, BLOAT_PRESET_DEFAULT },

    /* --- Optional Built-in Windows Apps & Xbox Preset --- */
    { "Microsoft.OneDrive", "Microsoft OneDrive", "Cloud & Sync",
      "OneDrive cloud storage sync client (uninstalled cleanly via WinGet).", "winget install Microsoft.OneDrive",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_WINGET, 0 },
    { "Microsoft.BingSearch", "Microsoft Bing Search", "AI & Search",
      "Integrates Web Search from Microsoft Bing into Windows Search.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.GamingApp", "Xbox App", "Gaming & Xbox",
      "Xbox gaming hub & PC Game Pass client (required to install some PC games).", "Microsoft Store: Xbox",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_XBOX },
    { "Microsoft.XboxGameOverlay", "Xbox Game Overlay", "Gaming & Xbox",
      "Game Bar overlay runtime. Note: removing can affect core parking/performance on some hybrid & X3D CPUs.", "Microsoft Store: Game Bar",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_XBOX },
    { "Microsoft.XboxGamingOverlay", "Xbox Game Bar", "Gaming & Xbox",
      "Win+G game capture & overlay. Note: removing can reduce performance on some modern AMD X3D / hybrid CPUs.", "Microsoft Store: Game Bar",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_XBOX },
    { "Microsoft.M365Companions", "Microsoft 365 Companions", "Productivity",
      "Taskbar companions for Microsoft 365 calendars, people, and files.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.OutlookForWindows", "Outlook for Windows (New)", "Communication",
      "Web-based Outlook email and calendar client.", "Microsoft Store: Outlook for Windows",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.YourPhone", "Phone Link", "Communication",
      "Connect Android or iPhone for notifications, messages, and calls.", "Microsoft Store: Phone Link",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "MicrosoftWindows.CrossDevice", "Mobile Devices Integration", "Communication",
      "Mobile device integration with File Explorer and camera features.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "MicrosoftWindows.Client.WebExperience", "Windows Widgets (Web Experience)", "AI & Search",
      "Powers the Windows 11 Widgets board and news feed.", "Microsoft Store: Windows Web Experience Pack",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.WidgetsPlatformRuntime", "Widgets Platform Runtime", "AI & Search",
      "Runtime required for Windows Widgets to function.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.StartExperiencesApp", "Start Experiences App", "AI & Search",
      "Powers Windows Widgets (My Feed) and Start cards.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "MicrosoftCorporationII.Windows365", "Windows App (Windows 365)", "Productivity",
      "Remote desktop and Cloud PC client.", "Microsoft Store: Windows App",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.RemoteDesktop", "Remote Desktop (Store)", "Productivity",
      "Legacy Microsoft Store Remote Desktop app (discontinued).", "Microsoft Store: Windows App",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.SurfaceHub", "Surface App", "Utilities",
      "Surface device settings and smart charging controls.", "Microsoft Store: Surface",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.Whiteboard", "Microsoft Whiteboard", "Productivity",
      "Digital collaborative whiteboard app.", "Microsoft Store: Whiteboard",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.ZuneMusic", "Windows Media Player", "Media & Utilities",
      "Built-in local audio and video player.", "Microsoft Store: Media Player",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.WindowsCamera", "Windows Camera", "Media & Utilities",
      "Built-in webcam photo and video app.", "Microsoft Store: Windows Camera",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.WindowsCalculator", "Calculator", "Utilities",
      "Built-in scientific and programmer calculator.", "Microsoft Store: Windows Calculator",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.ScreenSketch", "Snipping Tool", "Media & Utilities",
      "Built-in screenshot and screen recording utility.", "Microsoft Store: Snipping Tool",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.Paint", "Paint", "Media & Utilities",
      "Built-in image editor.", "Microsoft Store: Paint",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.MSPaint", "Paint 3D", "Media & Utilities",
      "Legacy 3D drawing app (discontinued).", "Discontinued",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.Windows.Photos", "Microsoft Photos", "Media & Utilities",
      "Built-in photo viewer and gallery.", "Microsoft Store: Microsoft Photos",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.WindowsNotepad", "Notepad", "Utilities",
      "Built-in Windows plain-text editor.", "Microsoft Store: Windows Notepad",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, 0 },

    /* --- OEM Software (Win11Debloat OEM Preset: Acer, ASUS, Dell, HP, Lenovo, LG, MSI, Samsung) --- */
    { "AD2F1837.OMENCommandCenter", "HP OMEN Gaming Hub", "OEM Software",
      "HP gaming hub for performance monitoring and device settings.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPAIExperienceCenter", "HP AI Experience Center", "OEM Software",
      "HP app preinstalled on HP AI PCs.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPConnectedMusic", "HP Connected Music", "OEM Software",
      "Legacy HP music app.", "Vendor site",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPConnectedPhotopoweredbySnapfish", "HP Connected Photo", "OEM Software",
      "Legacy HP photo syncing app.", "Vendor site",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPDesktopSupportUtilities", "HP Desktop Support Utilities", "OEM Software",
      "Displays HP PC model, serial number, and BIOS info.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPEasyClean", "HP Easy Clean", "OEM Software",
      "Temporarily disables keyboard/touchpad for cleaning.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPFileViewer", "HP File Viewer", "OEM Software",
      "HP preinstalled file viewer.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPJumpStarts", "HP JumpStarts", "OEM Software",
      "HP PC setup, registration, and app recommendations.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPPCHardwareDiagnosticsWindows", "HP PC Hardware Diagnostics", "OEM Software",
      "HP hardware diagnostic test suite.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPPowerManager", "HP Power Manager", "OEM Software",
      "Battery health and charging settings on HP laptops.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPPrinterControl", "HP Smart", "OEM Software",
      "Print, scan, and manage HP printers.", "Microsoft Store: HP Smart",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPPrivacySettings", "HP PC Privacy Settings", "OEM Software",
      "HP privacy and data-sharing settings.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPQuickDrop", "HP QuickDrop", "OEM Software",
      "Legacy HP file transfer app (discontinued).", "Discontinued",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPQuickTouch", "HP QuickTouch", "OEM Software",
      "Preinstalled HP QuickTouch utility.", "Vendor site",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPRegistration", "HP Registration", "OEM Software",
      "HP product registration prompt.", "Vendor site",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPSupportAssistant", "HP Support Assistant", "OEM Software",
      "HP support, driver updates, and diagnostics.", "hp.com",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPSureShieldAI", "HP Sure Shield AI", "OEM Software",
      "HP security utility.", "Vendor site",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPSystemInformation", "HP System Information", "OEM Software",
      "Displays HP hardware and BIOS information.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPWelcome", "HP Welcome", "OEM Software",
      "HP onboarding and welcome guide.", "Vendor site",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.HPWorkWell", "HP WorkWell", "OEM Software",
      "HP break reminder wellness app (discontinued).", "Discontinued",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AD2F1837.myHP", "myHP", "OEM Software",
      "HP device hub, audio, and support app.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AcerIncorporated.AcerCareCenterS", "Acer Care Center", "OEM Software",
      "Acer device diagnostics and maintenance app.", "acer.com",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "AcerIncorporated.AcerRegistration", "Acer Product Registration", "OEM Software",
      "Acer product registration prompt.", "acer.com",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "B9ECED6F.ASUSPCAssistant", "MyASUS", "OEM Software",
      "ASUS diagnostics, battery care, and fan controls.", "Microsoft Store: MyASUS",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "B9ECED6F.Glidex", "ASUS GlideX", "OEM Software",
      "ASUS screen sharing and file transfer app.", "Microsoft Store: GlideX",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "B9ECED6F.ScreenPadMaster", "ASUS ScreenXpert", "OEM Software",
      "ASUS window management and ScreenPad controls.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "9426MICRO-STARINTERNATION.MSICenter", "MSI Center", "OEM Software",
      "MSI device settings and hardware monitoring.", "Microsoft Store: MSI Center",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "9426MICRO-STARINTERNATION.BusinessCenter", "MSI Center Pro", "OEM Software",
      "MSI business device diagnostics and settings.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "E046963F.LenovoCompanion", "Lenovo Vantage", "OEM Software",
      "Lenovo OEM hub for device settings and updates.", "Microsoft Store: Lenovo Vantage",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "LenovoCompanyLimited.LenovoVantageService", "Lenovo Vantage Service", "OEM Software",
      "Background service component for Lenovo Vantage.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "E0469640.SmartAppearance", "Lenovo Smart Appearance", "OEM Software",
      "Lenovo webcam effects and video call filters.", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "DellInc.DellSupportAssistforPCs", "Dell SupportAssist", "OEM Software",
      "Dell OEM support, diagnostic, and update utility.", "dell.com",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "DellInc.DellDigitalDelivery", "Dell Digital Delivery", "OEM Software",
      "Dell software delivery utility (discontinued).", "Discontinued",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "DellInc.DellMobileConnect", "Dell Mobile Connect", "OEM Software",
      "Legacy Dell phone sync app (discontinued).", "Discontinued",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "LGElectronics.LGMonitorApp", "LG Monitor App Installer", "OEM Software",
      "Installs LG monitor utilities (Windows Update may re-offer when LG display connects).", "lg.com",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "SAMSUNGELECTRONICSCoLtd.*", "Samsung Galaxy Book App", "OEM Software",
      "Samsung OEM utility (Quick Share, Flow, Notes, Multi Control, Second Screen).", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },
    { "SAMSUNGELECTRONICSCO.LTD.*", "Samsung Galaxy Book App", "OEM Software",
      "Samsung OEM app (Bixby, Gallery, Studio, SmartThings, PENUP, Welcome).", "Microsoft Store",
      BLOAT_TIER_OPTIONAL, BLOAT_METHOD_APPX, BLOAT_PRESET_OEM },

    /* --- Caution / Unsafe (Win11Debloat recommendation = unsafe) --- */
    { "Microsoft.GetHelp", "Get Help", "System",
      "Caution: Required for several Windows 11 Troubleshooters and Settings diagnostics.", "Microsoft Store: Get Help",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.WindowsStore", "Microsoft Store", "System",
      "Caution: Removing Store makes installing/updating Store apps and recovery difficult.", "wsreset -i (PowerShell)",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.StorePurchaseApp", "Store Experience Host", "System",
      "Required for Microsoft Store purchases and app updates.", "Reinstall via Store",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.DesktopAppInstaller", "App Installer (WinGet)", "System",
      "Caution: Provides winget.exe — required by WinKit Apps & WinGet removal!", "GitHub: microsoft/winget-cli",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.WindowsTerminal*", "Windows Terminal", "System",
      "Protected: Default Windows terminal for PowerShell, CMD, and WSL (locked from removal).", "winget install Microsoft.WindowsTerminal",
      BLOAT_TIER_PROTECTED, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.Xbox.TCUI", "Xbox Live (TCUI)", "Gaming & Xbox",
      "Caution: Provides Xbox sign-in & profile dialogs required by many PC games.", "Microsoft Store",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.XboxIdentityProvider", "Xbox Identity Provider", "Gaming & Xbox",
      "Caution: Xbox sign-in framework required by Game Pass and Xbox games.", "Microsoft Store",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.XboxSpeechToTextOverlay", "Game Speech Window", "Gaming & Xbox",
      "Caution: Difficult to reinstall after removal; used for in-game speech accessibility.", "System component",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.SecHealthUI", "Windows Security", "System",
      "Caution: Windows Defender Security Center interface.", "System component",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.Edge", "Microsoft Edge", "System",
      "Caution: Default Windows browser; removing also removes the browser from Windows Sandbox.", "microsoft.com/edge",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_WINGET, 0 },
    { "Microsoft.MicrosoftEdge*", "Microsoft Edge", "System",
      "Caution: Built-in browser and WebView dependencies.", "microsoft.com/edge",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.HEIFImageExtension", "HEIF Image Extensions", "Media & Utilities",
      "Allows viewing iPhone/HEIC photos in Windows.", "Microsoft Store",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.VP9VideoExtensions", "VP9 Video Extensions", "Media & Utilities",
      "Hardware/software VP9 video decoding.", "Microsoft Store",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.WebMediaExtensions", "Web Media Extensions", "Media & Utilities",
      "OGG/Vorbis/Theora media codec support.", "Microsoft Store",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.WebpImageExtension", "WebP Image Extensions", "Media & Utilities",
      "Allows viewing WebP images in Explorer and Photos.", "Microsoft Store",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.AV1VideoExtension", "AV1 Video Extension", "Media & Utilities",
      "AV1 video codec support.", "Microsoft Store",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
    { "Microsoft.RawImageExtension", "Raw Image Extension", "Media & Utilities",
      "Camera RAW thumbnail and photo viewing.", "Microsoft Store",
      BLOAT_TIER_CAUTION, BLOAT_METHOD_APPX, 0 },
};

static const char *const k_protected_prefixes[] = {
    "Microsoft.VCLibs",
    "Microsoft.NET.",
    "Microsoft.UI.Xaml",
    "Microsoft.WindowsAppRuntime",
    "Microsoft.Services.Store.Engagement",
    "Microsoft.Win32WebViewHost",
    "Microsoft.WindowsTerminal",
    "Microsoft.Windows.ShellExperienceHost",
    "Microsoft.Windows.StartMenuExperienceHost",
    "Microsoft.Windows.Search",
    "Microsoft.Windows.CloudExperienceHost",
    "Microsoft.Windows.OOBENetwork",
    "Microsoft.Windows.ContentDeliveryManager",
    "Microsoft.AccountsControl",
    "Microsoft.AAD.BrokerPlugin",
    "Microsoft.BioEnrollment",
    "Microsoft.CredDialogHost",
    "Microsoft.LockApp",
    "Microsoft.ECApp",
    "MicrosoftWindows.Client.CBS",
    "MicrosoftWindows.Client.Core",
    "MicrosoftWindows.Client.FileExp",
    "MicrosoftWindows.Client.OOBE",
    "MicrosoftWindows.Client.Photon",
    "Windows.CBSPreview",
    "Windows.PrintDialog",
    "windows.immersivecontrolpanel",
};

static bool matches_pattern(const char *pattern, const char *name) {
    size_t plen = strlen(pattern);
    if (plen > 0 && pattern[plen - 1] == '*') {
        char prefix[128];
        if (plen - 1 >= sizeof prefix) return false;
        memcpy(prefix, pattern, plen - 1);
        prefix[plen - 1] = '\0';
        return str_starts_with_ci(name, prefix);
    }
    return bloat_str_eq_ci(pattern, name);
}

static void derive_friendly_name(const char *pkg_name, char *out, size_t cap) {
    const char *src = pkg_name;
    if (str_starts_with_ci(src, "Microsoft.Windows.")) src += 18;
    else if (str_starts_with_ci(src, "Microsoft.")) src += 10;
    else if (str_starts_with_ci(src, "MicrosoftCorporationII.")) src += 23;
    snprintf(out, cap, "%s", src[0] ? src : pkg_name);
}

void bloat_classify_package(const char *pkg_name, bool is_framework, bool non_removable,
                            bloat_app *out) {
    if (!out) return;
    if (!pkg_name) pkg_name = "";

    out->is_framework = is_framework;
    out->non_removable = non_removable;
    out->method = BLOAT_METHOD_APPX;
    out->presets = 0;

    bool protected_prefix = false;
    for (size_t i = 0; i < sizeof k_protected_prefixes / sizeof k_protected_prefixes[0]; ++i) {
        if (str_starts_with_ci(pkg_name, k_protected_prefixes[i])) {
            protected_prefix = true;
            break;
        }
    }

    for (size_t i = 0; i < sizeof k_app_catalog / sizeof k_app_catalog[0]; ++i) {
        if (matches_pattern(k_app_catalog[i].match, pkg_name)) {
            snprintf(out->display_name, sizeof out->display_name, "%s", k_app_catalog[i].display_name);
            snprintf(out->category, sizeof out->category, "%s", k_app_catalog[i].category);
            snprintf(out->description, sizeof out->description, "%s", k_app_catalog[i].description);
            snprintf(out->reinstall_hint, sizeof out->reinstall_hint, "%s", k_app_catalog[i].reinstall);
            out->method = k_app_catalog[i].method;
            out->presets = (is_framework || non_removable || protected_prefix) ? 0 : k_app_catalog[i].presets;
            out->tier = (is_framework || non_removable || protected_prefix)
                ? BLOAT_TIER_PROTECTED : k_app_catalog[i].tier;
            return;
        }
    }

    derive_friendly_name(pkg_name, out->display_name, sizeof out->display_name);
    if (is_framework || non_removable || protected_prefix) {
        out->tier = BLOAT_TIER_PROTECTED;
        snprintf(out->category, sizeof out->category, "System");
        snprintf(out->description, sizeof out->description,
                 is_framework ? "Shared app runtime framework required by Windows apps."
                              : "Protected Windows system package.");
        snprintf(out->reinstall_hint, sizeof out->reinstall_hint, "Protected system component");
    } else {
        out->tier = BLOAT_TIER_OPTIONAL;
        snprintf(out->category, sizeof out->category, "Installed App");
        snprintf(out->description, sizeof out->description, "Installed Windows Store / MSIX package.");
        snprintf(out->reinstall_hint, sizeof out->reinstall_hint, "Reinstall from Microsoft Store or vendor");
    }
}

/* ---------------- JSON & WinGet Parsers ---------------- */

static void copy_json_str(yyjson_val *obj, const char *key, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    yyjson_val *v = yyjson_obj_get(obj, key);
    if (!yyjson_is_str(v)) return;
    const char *s = yyjson_get_str(v);
    if (s) snprintf(out, cap, "%s", s);
}

static bool get_json_bool(yyjson_val *obj, const char *key) {
    yyjson_val *v = yyjson_obj_get(obj, key);
    return yyjson_is_bool(v) && yyjson_get_bool(v);
}

static void parse_one_appx(yyjson_val *obj, bloat_app_list *out) {
    if (!yyjson_is_obj(obj)) return;
    bloat_app app;
    memset(&app, 0, sizeof app);

    copy_json_str(obj, "Name", app.name, sizeof app.name);
    copy_json_str(obj, "PackageFullName", app.full_name, sizeof app.full_name);
    if (!app.name[0] || !app.full_name[0]) return;

    char raw_pub[256] = { 0 };
    copy_json_str(obj, "Publisher", raw_pub, sizeof raw_pub);
    bloat_clean_publisher(raw_pub, app.publisher, sizeof app.publisher);
    copy_json_str(obj, "Version", app.version, sizeof app.version);
    copy_json_str(obj, "InstallLocation", app.install_location, sizeof app.install_location);

    bool is_fw = get_json_bool(obj, "IsFramework") || get_json_bool(obj, "IsResourcePackage");
    bool non_rem = get_json_bool(obj, "NonRemovable");
    bloat_classify_package(app.name, is_fw, non_rem, &app);
    app.method = BLOAT_METHOD_APPX; /* Came from Get-AppxPackage */

    for (size_t i = 0; i < out->count; ++i) {
        if (bloat_str_eq_ci(out->items[i].full_name, app.full_name)) return;
    }
    bloat_app_list_push(out, &app);
}

bool bloat_parse_appx_json(const char *json, bloat_app_list *out) {
    if (!out) return false;
    bloat_app_list_free(out);
    if (!json) return true;

    const unsigned char *u = (const unsigned char *)json;
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) json += 3;
    while (*json && isspace((unsigned char)*json)) ++json;
    if (!*json) return true;

    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);

    if (yyjson_is_arr(root)) {
        size_t idx = 0, max = 0;
        yyjson_val *val = NULL;
        yyjson_arr_foreach(root, idx, max, val) {
            parse_one_appx(val, out);
        }
    } else if (yyjson_is_obj(root)) {
        parse_one_appx(root, out);
    }

    yyjson_doc_free(doc);
    return true;
}

static void merge_one_provisioned(yyjson_val *obj, bloat_app_list *apps) {
    if (!yyjson_is_obj(obj) || !apps) return;
    char disp[128] = { 0 };
    char pkg_name[220] = { 0 };
    copy_json_str(obj, "DisplayName", disp, sizeof disp);
    copy_json_str(obj, "PackageName", pkg_name, sizeof pkg_name);
    if (!disp[0] || !pkg_name[0]) return;

    for (size_t i = 0; i < apps->count; ++i) {
        if (bloat_str_eq_ci(apps->items[i].name, disp)) {
            apps->items[i].is_provisioned = true;
            snprintf(apps->items[i].provisioned_name, sizeof apps->items[i].provisioned_name,
                     "%s", pkg_name);
        }
    }
}

void bloat_merge_provisioned_json(const char *json, bloat_app_list *apps) {
    if (!json || !apps) return;
    const unsigned char *u = (const unsigned char *)json;
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) json += 3;
    while (*json && isspace((unsigned char)*json)) ++json;
    if (!*json) return;

    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_arr(root)) {
        size_t idx = 0, max = 0;
        yyjson_val *val = NULL;
        yyjson_arr_foreach(root, idx, max, val) {
            merge_one_provisioned(val, apps);
        }
    } else if (yyjson_is_obj(root)) {
        merge_one_provisioned(root, apps);
    }
    yyjson_doc_free(doc);
}

static bool has_winget_id_token(const char *output, const char *id) {
    if (!output || !id || !id[0]) return false;
    size_t id_len = strlen(id);
    const char *p = output;
    while (*p) {
        if (tolower((unsigned char)*p) == tolower((unsigned char)id[0])) {
            bool match = true;
            for (size_t i = 0; i < id_len; ++i) {
                if (!p[i] || tolower((unsigned char)p[i]) != tolower((unsigned char)id[i])) {
                    match = false;
                    break;
                }
            }
            if (match) {
                bool left_ok = (p == output) || isspace((unsigned char)p[-1]);
                bool right_ok = (p[id_len] == '\0') || isspace((unsigned char)p[id_len]);
                if (left_ok && right_ok) return true;
            }
        }
        ++p;
    }
    return false;
}

size_t bloat_merge_winget_list(const char *winget_output, bloat_app_list *apps) {
    if (!winget_output || !winget_output[0] || !apps) return 0;

    static const struct {
        const char *id;
        const char *publisher;
    } k_winget_targets[] = {
        { "Microsoft.OneDrive", "Microsoft Corporation" },
        { "XP9CXNGPPJ97XX",     "Microsoft Corporation" }, /* Microsoft Copilot Store/WinGet */
        { "Microsoft.Edge",     "Microsoft Corporation" },
    };

    size_t added = 0;
    for (size_t i = 0; i < sizeof k_winget_targets / sizeof k_winget_targets[0]; ++i) {
        const char *id = k_winget_targets[i].id;
        if (!has_winget_id_token(winget_output, id)) continue;

        /* Skip if already listed (e.g. Copilot already found as Appx) */
        bool dup = false;
        for (size_t j = 0; j < apps->count; ++j) {
            if (bloat_str_eq_ci(apps->items[j].name, id) ||
                bloat_str_eq_ci(apps->items[j].full_name, id) ||
                (bloat_str_eq_ci(id, "XP9CXNGPPJ97XX") && bloat_str_eq_ci(apps->items[j].name, "Microsoft.Copilot"))) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        bloat_app app;
        memset(&app, 0, sizeof app);
        snprintf(app.name, sizeof app.name, "%s", id);
        snprintf(app.full_name, sizeof app.full_name, "%s", id);
        snprintf(app.publisher, sizeof app.publisher, "%s", k_winget_targets[i].publisher);
        bloat_classify_package(id, false, false, &app);
        app.method = BLOAT_METHOD_WINGET;
        if (bloat_app_list_push(apps, &app)) added++;
    }
    return added;
}

/* ---------------- Optional Capabilities / Features Parser ---------------- */

typedef struct {
    const char *prefix;
    const char *display;
    const char *desc;
    bloat_tier tier;
} bloat_cap_entry;

static const bloat_cap_entry k_cap_catalog[] = {
    { "App.StepsRecorder", "Steps Recorder", "Legacy troubleshooting screen capture tool (deprecated).", BLOAT_TIER_RECOMMENDED },
    { "App.Support.QuickAssist", "Quick Assist (Capability)", "Remote help utility capability.", BLOAT_TIER_RECOMMENDED },
    { "Browser.InternetExplorer", "Internet Explorer Mode", "Legacy IE11 compatibility runtime.", BLOAT_TIER_RECOMMENDED },
    { "MathRecognizer", "Math Input Panel", "Handwriting math equation recognizer.", BLOAT_TIER_RECOMMENDED },
    { "Media.WindowsMediaPlayer", "Windows Media Player (Legacy)", "Legacy Win32 Windows Media Player 12.", BLOAT_TIER_RECOMMENDED },
    { "Microsoft.Windows.WordPad", "WordPad", "Deprecated basic RTF editor.", BLOAT_TIER_RECOMMENDED },
    { "Print.Fax.Scan", "Windows Fax and Scan", "Legacy telephone fax & scanner utility.", BLOAT_TIER_RECOMMENDED },
    { "Hello.Face", "Windows Hello Face", "Infrared facial recognition login support.", BLOAT_TIER_OPTIONAL },
    { "OneCoreUAP.OneSync", "OneSync (Mail/Contacts Sync)", "Sync engine for built-in Mail, Contacts, and Calendar.", BLOAT_TIER_OPTIONAL },
    { "OpenSSH.Client", "OpenSSH Client", "Command-line ssh / scp / sftp client.", BLOAT_TIER_CAUTION },
    { "Microsoft.Windows.PowerShell.ISE", "PowerShell ISE", "Legacy PowerShell script editor.", BLOAT_TIER_OPTIONAL },
};

static void parse_one_capability(yyjson_val *obj, bloat_feature_list *out) {
    if (!yyjson_is_obj(obj)) return;
    bloat_feature f;
    memset(&f, 0, sizeof f);
    copy_json_str(obj, "Name", f.name, sizeof f.name);
    copy_json_str(obj, "State", f.state, sizeof f.state);
    if (!f.name[0]) return;
    if (f.state[0] && !bloat_str_eq_ci(f.state, "Installed") && !bloat_str_eq_ci(f.state, "2")) {
        return;
    }
    f.is_capability = true;
    snprintf(f.state, sizeof f.state, "Installed");

    bool matched = false;
    for (size_t i = 0; i < sizeof k_cap_catalog / sizeof k_cap_catalog[0]; ++i) {
        if (str_starts_with_ci(f.name, k_cap_catalog[i].prefix)) {
            snprintf(f.display_name, sizeof f.display_name, "%s", k_cap_catalog[i].display);
            snprintf(f.description, sizeof f.description, "%s", k_cap_catalog[i].desc);
            f.tier = k_cap_catalog[i].tier;
            matched = true;
            break;
        }
    }
    if (!matched) {
        if (str_starts_with_ci(f.name, "Language.") ||
            str_starts_with_ci(f.name, "Microsoft.Windows.Notepad") ||
            str_starts_with_ci(f.name, "Microsoft.Windows.MSPaint")) {
            return;
        }
        if (!str_starts_with_ci(f.name, "App.") &&
            !str_starts_with_ci(f.name, "Print.") &&
            !str_starts_with_ci(f.name, "Media.") &&
            !str_starts_with_ci(f.name, "Browser.") &&
            !str_starts_with_ci(f.name, "XPS.")) {
            return;
        }
        snprintf(f.display_name, sizeof f.display_name, "%s", f.name);
        char *tilde = strchr(f.display_name, '~');
        if (tilde) *tilde = '\0';
        snprintf(f.description, sizeof f.description, "Optional Windows capability (%s).", f.display_name);
        f.tier = BLOAT_TIER_OPTIONAL;
    }

    bloat_feature_list_push(out, &f);
}

bool bloat_parse_capabilities_json(const char *json, bloat_feature_list *out) {
    if (!out) return false;
    bloat_feature_list_free(out);
    if (!json) return true;

    const unsigned char *u = (const unsigned char *)json;
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) json += 3;
    while (*json && isspace((unsigned char)*json)) ++json;
    if (!*json) return true;

    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_arr(root)) {
        size_t idx = 0, max = 0;
        yyjson_val *val = NULL;
        yyjson_arr_foreach(root, idx, max, val) {
            parse_one_capability(val, out);
        }
    } else if (yyjson_is_obj(root)) {
        parse_one_capability(root, out);
    }
    yyjson_doc_free(doc);
    return true;
}

/* ---------------- StartupApproved 12-byte format ---------------- */

bool bloat_startup_approved_is_enabled(const uint8_t *data, size_t len) {
    if (!data || len < 4) return true;
    return (data[0] & 1u) == 0;
}

void bloat_startup_approved_make(bool enabled, uint8_t out[12]) {
    if (!out) return;
    memset(out, 0, 12);
    out[0] = enabled ? 0x02u : 0x03u;
}
