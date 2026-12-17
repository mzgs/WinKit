#include "apps_popular.h"
#include "winget_parser.h"
#include <cui/cui_icons.h>

static const apps_popular_category_info k_categories[APPS_POPULAR_CAT_COUNT] = {
    [APPS_POPULAR_CAT_BROWSERS] = {
        .label = "Browsers",
        .icon = CUI_ICON_GLOBE,
    },
    [APPS_POPULAR_CAT_DEVELOPMENT] = {
        .label = "Development",
        .icon = CUI_ICON_CODE,
    },
    [APPS_POPULAR_CAT_UTILITIES] = {
        .label = "Utilities",
        .icon = CUI_ICON_SLIDERS_HORIZONTAL,
    },
    [APPS_POPULAR_CAT_MEDIA] = {
        .label = "Media & Creative",
        .icon = CUI_ICON_VIDEO,
    },
    [APPS_POPULAR_CAT_COMMUNICATION] = {
        .label = "Communication",
        .icon = CUI_ICON_MESSAGE_SQUARE,
    },
    [APPS_POPULAR_CAT_PRODUCTIVITY] = {
        .label = "Productivity",
        .icon = CUI_ICON_FILE_TEXT,
    },
    [APPS_POPULAR_CAT_GAMING] = {
        .label = "Gaming",
        .icon = CUI_ICON_ROCKET,
    },
};

/* 50 curated popular Windows apps with verified WinGet package IDs, ordered by popularity. */
static const apps_popular_entry k_popular_apps[] = {
    {
        .name = "Google Chrome",
        .id = "Google.Chrome",
        .description = "Fast, widely used Chromium web browser by Google.",
        .source = "winget",
        .homepage_url = "https://www.google.com/chrome/",
        .category = APPS_POPULAR_CAT_BROWSERS,
    },
    {
        .name = "Mozilla Firefox",
        .id = "Mozilla.Firefox",
        .description = "Open-source browser focused on privacy and customization.",
        .source = "winget",
        .homepage_url = "https://www.mozilla.org/firefox/",
        .category = APPS_POPULAR_CAT_BROWSERS,
    },
    {
        .name = "7-Zip",
        .id = "7zip.7zip",
        .description = "Lightweight open-source file archiver with high compression.",
        .source = "winget",
        .homepage_url = "https://www.7-zip.org/",
        .category = APPS_POPULAR_CAT_UTILITIES,
    },
    {
        .name = "VLC media player",
        .id = "VideoLAN.VLC",
        .description = "Free media player supporting nearly any audio or video format.",
        .source = "winget",
        .homepage_url = "https://www.videolan.org/vlc/",
        .category = APPS_POPULAR_CAT_MEDIA,
    },
    {
        .name = "Visual Studio Code",
        .id = "Microsoft.VisualStudioCode",
        .description = "Lightweight, extensible code editor with Git and debugging.",
        .source = "winget",
        .homepage_url = "https://code.visualstudio.com/",
        .category = APPS_POPULAR_CAT_DEVELOPMENT,
    },
    {
        .name = "Discord",
        .id = "Discord.Discord",
        .description = "Voice, video, and community chat app for friends and teams.",
        .source = "winget",
        .homepage_url = "https://discord.com/",
        .category = APPS_POPULAR_CAT_COMMUNICATION,
    },
    {
        .name = "Steam",
        .id = "Valve.Steam",
        .description = "PC gaming storefront, launcher, and library manager.",
        .source = "winget",
        .homepage_url = "https://store.steampowered.com/",
        .category = APPS_POPULAR_CAT_GAMING,
    },
    {
        .name = "Microsoft PowerToys",
        .id = "Microsoft.PowerToys",
        .description = "Official suite of power-user utilities for customizing Windows.",
        .source = "winget",
        .homepage_url = "https://github.com/microsoft/PowerToys",
        .category = APPS_POPULAR_CAT_UTILITIES,
    },
    {
        .name = "Spotify",
        .id = "Spotify.Spotify",
        .description = "Music and podcast streaming desktop client.",
        .source = "winget",
        .homepage_url = "https://www.spotify.com/",
        .category = APPS_POPULAR_CAT_MEDIA,
    },
    {
        .name = "Git",
        .id = "Git.Git",
        .description = "Distributed version control system for tracking source code.",
        .source = "winget",
        .homepage_url = "https://git-scm.com/",
        .category = APPS_POPULAR_CAT_DEVELOPMENT,
    },
    {
        .name = "Notepad++",
        .id = "Notepad++.Notepad++",
        .description = "Fast, lightweight text and source code editor for Windows.",
        .source = "winget",
        .homepage_url = "https://notepad-plus-plus.org/",
        .category = APPS_POPULAR_CAT_DEVELOPMENT,
    },
    {
        .name = "OBS Studio",
        .id = "OBSProject.OBSStudio",
        .description = "Open-source software for video recording and live streaming.",
        .source = "winget",
        .homepage_url = "https://obsproject.com/",
        .category = APPS_POPULAR_CAT_MEDIA,
    },
    {
        .name = "Brave",
        .id = "Brave.Brave",
        .description = "Privacy-first Chromium browser with built-in ad blocking.",
        .source = "winget",
        .homepage_url = "https://brave.com/",
        .category = APPS_POPULAR_CAT_BROWSERS,
    },
    {
        .name = "Everything",
        .id = "voidtools.Everything",
        .description = "Instant filename search engine across local NTFS drives.",
        .source = "winget",
        .homepage_url = "https://www.voidtools.com/",
        .category = APPS_POPULAR_CAT_UTILITIES,
    },
    {
        .name = "Telegram Desktop",
        .id = "Telegram.TelegramDesktop",
        .description = "Fast, cloud-synced desktop messaging application.",
        .source = "winget",
        .homepage_url = "https://desktop.telegram.org/",
        .category = APPS_POPULAR_CAT_COMMUNICATION,
    },
    {
        .name = "WinRAR",
        .id = "RARLab.WinRAR",
        .description = "Classic archive manager supporting RAR, ZIP, and 7Z files.",
        .source = "winget",
        .homepage_url = "https://www.win-rar.com/",
        .category = APPS_POPULAR_CAT_UTILITIES,
    },
    {
        .name = "Bitwarden",
        .id = "Bitwarden.Bitwarden",
        .description = "Open-source cross-platform password and passkey manager.",
        .source = "winget",
        .homepage_url = "https://bitwarden.com/",
        .category = APPS_POPULAR_CAT_UTILITIES,
    },
    {
        .name = "Obsidian",
        .id = "Obsidian.Obsidian",
        .description = "Private, local-first Markdown notes and knowledge base.",
        .source = "winget",
        .homepage_url = "https://obsidian.md/",
        .category = APPS_POPULAR_CAT_PRODUCTIVITY,
    },
    {
        .name = "LibreOffice",
        .id = "TheDocumentFoundation.LibreOffice",
        .description = "Free open-source office suite for documents and spreadsheets.",
        .source = "winget",
        .homepage_url = "https://www.libreoffice.org/",
        .category = APPS_POPULAR_CAT_PRODUCTIVITY,
    },
    {
        .name = "ShareX",
        .id = "ShareX.ShareX",
        .description = "Screen capture, video recording, and sharing toolkit.",
        .source = "winget",
        .homepage_url = "https://getsharex.com/",
        .category = APPS_POPULAR_CAT_UTILITIES,
    },
    {
        .name = "Windows Terminal",
        .id = "Microsoft.WindowsTerminal",
        .description = "Modern tabbed terminal for PowerShell, CMD, and WSL.",
        .source = "winget",
        .homepage_url = "https://github.com/microsoft/terminal",
        .category = APPS_POPULAR_CAT_DEVELOPMENT,
    },
    {
        .name = "Python 3.14",
        .id = "Python.Python.3.14",
        .description = "Popular general-purpose programming language and runtime.",
        .source = "winget",
        .homepage_url = "https://www.python.org/",
        .category = APPS_POPULAR_CAT_DEVELOPMENT,
    },
    {
        .name = "Node.js LTS",
        .id = "OpenJS.NodeJS.LTS",
        .description = "Long-term support JavaScript runtime built on Chrome V8.",
        .source = "winget",
        .homepage_url = "https://nodejs.org/",
        .category = APPS_POPULAR_CAT_DEVELOPMENT,
    },
    {
        .name = "qBittorrent",
        .id = "qBittorrent.qBittorrent",
        .description = "Clean, ad-free open-source BitTorrent client.",
        .source = "winget",
        .homepage_url = "https://www.qbittorrent.org/",
        .category = APPS_POPULAR_CAT_UTILITIES,
    },
    {
        .name = "Zoom Workplace",
        .id = "Zoom.Zoom",
        .description = "Video meetings, webinars, and screen sharing client.",
        .source = "winget",
        .homepage_url = "https://zoom.us/",
        .category = APPS_POPULAR_CAT_COMMUNICATION,
    },
    {
        .name = "Notion",
        .id = "Notion.Notion",
        .description = "All-in-one workspace for docs, wikis, and projects.",
        .source = "winget",
        .homepage_url = "https://www.notion.so/",
        .category = APPS_POPULAR_CAT_PRODUCTIVITY,
    },
    {
        .name = "Blender",
        .id = "BlenderFoundation.Blender",
        .description = "Open-source 3D suite for modeling, animation, and VFX.",
        .source = "winget",
        .homepage_url = "https://www.blender.org/",
        .category = APPS_POPULAR_CAT_MEDIA,
    },
    {
        .name = "Paint.NET",
        .id = "dotPDN.PaintDotNet",
        .description = "Fast, intuitive image and photo editor built for Windows.",
        .source = "winget",
        .homepage_url = "https://www.getpaint.net/",
        .category = APPS_POPULAR_CAT_MEDIA,
    },
    {
        .name = "GIMP",
        .id = "GIMP.GIMP.3",
        .description = "Full-featured open-source raster graphics and photo editor.",
        .source = "winget",
        .homepage_url = "https://www.gimp.org/",
        .category = APPS_POPULAR_CAT_MEDIA,
    },
    {
        .name = "WizTree",
        .id = "AntibodySoftware.WizTree",
        .description = "High-speed disk space analyzer that finds large files fast.",
        .source = "winget",
        .homepage_url = "https://diskanalyzer.com/",
        .category = APPS_POPULAR_CAT_UTILITIES,
    },
    {
        .name = "Epic Games Launcher",
        .id = "EpicGames.EpicGamesLauncher",
        .description = "PC games store, library launcher, and Unreal Engine hub.",
        .source = "winget",
        .homepage_url = "https://store.epicgames.com/",
        .category = APPS_POPULAR_CAT_GAMING,
    },
    {
        .name = "Slack",
        .id = "SlackTechnologies.Slack",
        .description = "Workplace messaging, channels, and team collaboration app.",
        .source = "winget",
        .homepage_url = "https://slack.com/",
        .category = APPS_POPULAR_CAT_COMMUNICATION,
    },
    {
        .name = "SumatraPDF",
        .id = "SumatraPDF.SumatraPDF",
        .description = "Ultra-fast, lightweight PDF, EPUB, and comic book reader.",
        .source = "winget",
        .homepage_url = "https://www.sumatrapdfreader.org/",
        .category = APPS_POPULAR_CAT_PRODUCTIVITY,
    },
    {
        .name = "Adobe Acrobat Reader",
        .id = "Adobe.Acrobat.Reader.64-bit",
        .description = "Official PDF viewer, form filler, and annotation tool.",
        .source = "winget",
        .homepage_url = "https://www.adobe.com/acrobat/",
        .category = APPS_POPULAR_CAT_PRODUCTIVITY,
    },
    {
        .name = "Rufus",
        .id = "Rufus.Rufus",
        .description = "Lightweight utility to format and create bootable USB drives.",
        .source = "winget",
        .homepage_url = "https://rufus.ie/",
        .category = APPS_POPULAR_CAT_UTILITIES,
    },
    {
        .name = "HWiNFO",
        .id = "REALiX.HWiNFO",
        .description = "In-depth hardware analysis and real-time sensor monitoring.",
        .source = "winget",
        .homepage_url = "https://www.hwinfo.com/",
        .category = APPS_POPULAR_CAT_UTILITIES,
    },
    {
        .name = "Docker Desktop",
        .id = "Docker.DockerDesktop",
        .description = "Build, run, and manage containerized apps on Windows.",
        .source = "winget",
        .homepage_url = "https://www.docker.com/",
        .category = APPS_POPULAR_CAT_DEVELOPMENT,
    },
    {
        .name = "LocalSend",
        .id = "LocalSend.LocalSend",
        .description = "Share files securely with nearby devices over local Wi-Fi.",
        .source = "winget",
        .homepage_url = "https://localsend.org/",
        .category = APPS_POPULAR_CAT_UTILITIES,
    },
    {
        .name = "Audacity",
        .id = "Audacity.Audacity",
        .description = "Open-source multi-track audio recorder and editor.",
        .source = "winget",
        .homepage_url = "https://www.audacityteam.org/",
        .category = APPS_POPULAR_CAT_MEDIA,
    },
    {
        .name = "HandBrake",
        .id = "HandBrake.HandBrake",
        .description = "Open-source video transcoder for converting media files.",
        .source = "winget",
        .homepage_url = "https://handbrake.fr/",
        .category = APPS_POPULAR_CAT_MEDIA,
    },
    {
        .name = "Postman",
        .id = "Postman.Postman",
        .description = "API platform for building, testing, and documenting requests.",
        .source = "winget",
        .homepage_url = "https://www.postman.com/",
        .category = APPS_POPULAR_CAT_DEVELOPMENT,
    },
    {
        .name = "GitHub Desktop",
        .id = "GitHub.GitHubDesktop",
        .description = "Visual Git client integrated with GitHub workflows.",
        .source = "winget",
        .homepage_url = "https://desktop.github.com/",
        .category = APPS_POPULAR_CAT_DEVELOPMENT,
    },
    {
        .name = "JetBrains Toolbox",
        .id = "JetBrains.Toolbox",
        .description = "Manage and update JetBrains IDEs from a single tray app.",
        .source = "winget",
        .homepage_url = "https://www.jetbrains.com/toolbox-app/",
        .category = APPS_POPULAR_CAT_DEVELOPMENT,
    },
    {
        .name = "Signal",
        .id = "OpenWhisperSystems.Signal",
        .description = "End-to-end encrypted private messaging and calling app.",
        .source = "winget",
        .homepage_url = "https://signal.org/",
        .category = APPS_POPULAR_CAT_COMMUNICATION,
    },
    {
        .name = "Vivaldi",
        .id = "Vivaldi.Vivaldi",
        .description = "Power-user browser with workspaces, tab stacks, and notes.",
        .source = "winget",
        .homepage_url = "https://vivaldi.com/",
        .category = APPS_POPULAR_CAT_BROWSERS,
    },
    {
        .name = "Zen Browser",
        .id = "Zen-Team.Zen-Browser",
        .description = "Firefox-based browser with vertical tabs and split views.",
        .source = "winget",
        .homepage_url = "https://zen-browser.app/",
        .category = APPS_POPULAR_CAT_BROWSERS,
    },
    {
        .name = "GOG Galaxy",
        .id = "GOG.Galaxy",
        .description = "Unified game library launcher and DRM-free PC game store.",
        .source = "winget",
        .homepage_url = "https://www.gog.com/galaxy",
        .category = APPS_POPULAR_CAT_GAMING,
    },
    {
        .name = "Playnite",
        .id = "Playnite.Playnite",
        .description = "Open-source game library manager unifying PC storefronts.",
        .source = "winget",
        .homepage_url = "https://playnite.link/",
        .category = APPS_POPULAR_CAT_GAMING,
    },
    {
        .name = "MSI Afterburner",
        .id = "Guru3D.Afterburner",
        .description = "GPU monitoring, fan curve control, and in-game overlay tool.",
        .source = "winget",
        .homepage_url = "https://www.msi.com/Landing/afterburner/graphics-cards",
        .category = APPS_POPULAR_CAT_GAMING,
    },
    {
        .name = "Inkscape",
        .id = "Inkscape.Inkscape",
        .description = "Professional open-source SVG vector graphics editor.",
        .source = "winget",
        .homepage_url = "https://inkscape.org/",
        .category = APPS_POPULAR_CAT_MEDIA,
    },
};

const apps_popular_category_info *apps_popular_category_meta(apps_popular_category cat) {
    if (cat < 0 || cat >= APPS_POPULAR_CAT_COUNT) return NULL;
    return &k_categories[cat];
}

size_t apps_popular_count(void) {
    return sizeof k_popular_apps / sizeof k_popular_apps[0];
}

const apps_popular_entry *apps_popular_get(size_t index) {
    if (index >= apps_popular_count()) return NULL;
    return &k_popular_apps[index];
}

const apps_popular_entry *apps_popular_find_by_id(const char *id) {
    if (!id || !id[0]) return NULL;
    size_t n = apps_popular_count();
    for (size_t i = 0; i < n; ++i) {
        if (winget_str_eq_ci(k_popular_apps[i].id, id)) {
            return &k_popular_apps[i];
        }
    }
    return NULL;
}
