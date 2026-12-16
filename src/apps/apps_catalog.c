#include "apps_catalog.h"
#include "winget_parser.h"
#include <cui/cui_icons.h>

static const apps_category_info k_categories[APPS_CAT_COUNT] = {
    [APPS_CAT_BROWSERS] = {
        .label = "Browsers",
        .icon = CUI_ICON_GLOBE,
    },
    [APPS_CAT_DEVELOPMENT] = {
        .label = "Development",
        .icon = CUI_ICON_CODE,
    },
    [APPS_CAT_UTILITIES] = {
        .label = "Utilities",
        .icon = CUI_ICON_SLIDERS_HORIZONTAL,
    },
    [APPS_CAT_MEDIA] = {
        .label = "Media & Graphics",
        .icon = CUI_ICON_VIDEO,
    },
    [APPS_CAT_COMMUNICATION] = {
        .label = "Communication",
        .icon = CUI_ICON_MESSAGE_SQUARE,
    },
    [APPS_CAT_DOCUMENTS] = {
        .label = "Documents",
        .icon = CUI_ICON_FILE_TEXT,
    },
    [APPS_CAT_GAMING] = {
        .label = "Gaming",
        .icon = CUI_ICON_ROCKET,
    },
};

static const apps_catalog_entry k_catalog[] = {
    /* Browsers */
    {
        .name = "Mozilla Firefox",
        .id = "Mozilla.Firefox",
        .description = "Open-source web browser focused on privacy and customization.",
        .domain = "firefox.com",
        .category = APPS_CAT_BROWSERS,
    },
    {
        .name = "Google Chrome",
        .id = "Google.Chrome",
        .description = "Fast Chromium-based web browser by Google.",
        .domain = "google.com/chrome",
        .category = APPS_CAT_BROWSERS,
    },
    {
        .name = "Brave",
        .id = "Brave.Brave",
        .description = "Privacy-first Chromium browser with built-in ad and tracker blocking.",
        .domain = "brave.com",
        .category = APPS_CAT_BROWSERS,
    },
    {
        .name = "Vivaldi",
        .id = "Vivaldi.Vivaldi",
        .description = "Power-user browser with workspaces, tab stacking, and deep tweaks.",
        .domain = "vivaldi.com",
        .category = APPS_CAT_BROWSERS,
    },
    {
        .name = "Zen Browser",
        .id = "Zen-Team.Zen-Browser",
        .description = "Firefox-based browser with vertical tabs and clean split views.",
        .domain = "zen-browser.app",
        .category = APPS_CAT_BROWSERS,
    },
    {
        .name = "Tor Browser",
        .id = "TorProject.TorBrowser",
        .description = "Anonymous browsing routed through the Tor network.",
        .domain = "torproject.org",
        .category = APPS_CAT_BROWSERS,
    },

    /* Development */
    {
        .name = "Visual Studio Code",
        .id = "Microsoft.VisualStudioCode",
        .description = "Extensible code editor with Git, debugging, and rich language support.",
        .domain = "code.visualstudio.com",
        .category = APPS_CAT_DEVELOPMENT,
    },
    {
        .name = "Git",
        .id = "Git.Git",
        .description = "Distributed version control system and Git Bash tools for Windows.",
        .domain = "git-scm.com",
        .category = APPS_CAT_DEVELOPMENT,
    },
    {
        .name = "Windows Terminal",
        .id = "Microsoft.WindowsTerminal",
        .description = "Modern tabbed terminal for PowerShell, CMD, and WSL.",
        .domain = "learn.microsoft.com",
        .category = APPS_CAT_DEVELOPMENT,
    },
    {
        .name = "GitHub Desktop",
        .id = "GitHub.GitHubDesktop",
        .description = "Graphical Git client for repositories, branches, and pull requests.",
        .domain = "desktop.github.com",
        .category = APPS_CAT_DEVELOPMENT,
    },
    {
        .name = "Python 3.13",
        .id = "Python.Python.3.13",
        .description = "Python runtime, standard library, and pip package manager.",
        .domain = "python.org",
        .category = APPS_CAT_DEVELOPMENT,
    },
    {
        .name = "Node.js LTS",
        .id = "OpenJS.NodeJS.LTS",
        .description = "Long-term support JavaScript runtime and npm toolchain.",
        .domain = "nodejs.org",
        .category = APPS_CAT_DEVELOPMENT,
    },
    {
        .name = "Docker Desktop",
        .id = "Docker.DockerDesktop",
        .description = "Build, run, and manage containers locally with WSL 2 support.",
        .domain = "docker.com",
        .category = APPS_CAT_DEVELOPMENT,
    },
    {
        .name = "Notepad++",
        .id = "Notepad++.Notepad++",
        .description = "Fast, lightweight source code and text editor for Windows.",
        .domain = "notepad-plus-plus.org",
        .category = APPS_CAT_DEVELOPMENT,
    },
    {
        .name = "Neovim",
        .id = "Neovim.Neovim",
        .description = "Hyperextensible Vim-based terminal text editor.",
        .domain = "neovim.io",
        .category = APPS_CAT_DEVELOPMENT,
    },
    {
        .name = "Sublime Text 4",
        .id = "SublimeHQ.SublimeText.4",
        .description = "High-performance code and markup editor.",
        .domain = "sublimetext.com",
        .category = APPS_CAT_DEVELOPMENT,
    },
    {
        .name = "Postman",
        .id = "Postman.Postman",
        .description = "API client for testing, debugging, and documenting HTTP endpoints.",
        .domain = "postman.com",
        .category = APPS_CAT_DEVELOPMENT,
    },
    {
        .name = "WinSCP",
        .id = "WinSCP.WinSCP",
        .description = "Graphical SFTP, FTP, SCP, and S3 file transfer client.",
        .domain = "winscp.net",
        .category = APPS_CAT_DEVELOPMENT,
    },

    /* Utilities */
    {
        .name = "7-Zip",
        .id = "7zip.7zip",
        .description = "Open-source file archiver with high compression ratios.",
        .domain = "7-zip.org",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "NanaZip",
        .id = "M2Team.NanaZip",
        .description = "Modern Windows 11-native fork of 7-Zip with context menu support.",
        .domain = NULL,
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "Everything",
        .id = "voidtools.Everything",
        .description = "Instant NTFS file and folder search across local drives.",
        .domain = "voidtools.com",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "Microsoft PowerToys",
        .id = "Microsoft.PowerToys",
        .description = "Power-user suite: FancyZones, Command Palette, Color Picker, and more.",
        .domain = "learn.microsoft.com",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "WizTree",
        .id = "AntibodySoftware.WizTree",
        .description = "Ultra-fast disk space analyzer that reads the NTFS MFT directly.",
        .domain = "diskanalyzer.com",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "ShareX",
        .id = "ShareX.ShareX",
        .description = "Open-source screenshot, screen recording, and workflow capture tool.",
        .domain = "getsharex.com",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "QuickLook",
        .id = "QL-Win.QuickLook",
        .description = "Press Space in Explorer to instantly preview files.",
        .domain = "pooi.moe",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "AutoHotkey",
        .id = "AutoHotkey.AutoHotkey",
        .description = "Windows automation scripting for hotkeys, macros, and remapping.",
        .domain = "autohotkey.com",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "Rufus",
        .id = "Rufus.Rufus",
        .description = "Create bootable USB drives from Windows and Linux ISO images.",
        .domain = "rufus.ie",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "HWiNFO",
        .id = "REALiX.HWiNFO",
        .description = "Detailed hardware diagnostics, sensor monitoring, and reporting.",
        .domain = "hwinfo.com",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "CPU-Z",
        .id = "CPUID.CPU-Z",
        .description = "System profiler reporting CPU, motherboard, memory, and GPU specs.",
        .domain = "cpuid.com",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "Bitwarden",
        .id = "Bitwarden.Bitwarden",
        .description = "Open-source cross-platform password manager.",
        .domain = "bitwarden.com",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "KeePassXC",
        .id = "KeePassXCTeam.KeePassXC",
        .description = "Offline, open-source encrypted password vault.",
        .domain = "keepassxc.org",
        .category = APPS_CAT_UTILITIES,
    },
    {
        .name = "Sysinternals Suite",
        .id = "Microsoft.Sysinternals.Suite",
        .description = "Process Explorer, Autoruns, Procmon, and Windows troubleshooting tools.",
        .domain = "sysinternals.com",
        .category = APPS_CAT_UTILITIES,
    },

    /* Media & Graphics */
    {
        .name = "VLC media player",
        .id = "VideoLAN.VLC",
        .description = "Versatile open-source media player supporting almost every format.",
        .domain = "videolan.org",
        .category = APPS_CAT_MEDIA,
    },
    {
        .name = "mpv",
        .id = "shinchiro.mpv",
        .description = "Minimalist, hardware-accelerated video player with Lua scripting.",
        .domain = "mpv.io",
        .category = APPS_CAT_MEDIA,
    },
    {
        .name = "OBS Studio",
        .id = "OBSProject.OBSStudio",
        .description = "Open-source screen recording, scene compositing, and live streaming.",
        .domain = "obsproject.com",
        .category = APPS_CAT_MEDIA,
    },
    {
        .name = "HandBrake",
        .id = "HandBrake.HandBrake",
        .description = "Open-source video transcoder with modern codec presets.",
        .domain = "handbrake.fr",
        .category = APPS_CAT_MEDIA,
    },
    {
        .name = "FFmpeg",
        .id = "Gyan.FFmpeg",
        .description = "Command-line audio and video processing framework.",
        .domain = "ffmpeg.org",
        .category = APPS_CAT_MEDIA,
    },
    {
        .name = "Audacity",
        .id = "Audacity.Audacity",
        .description = "Free multi-track audio recorder and waveform editor.",
        .domain = "audacityteam.org",
        .category = APPS_CAT_MEDIA,
    },
    {
        .name = "GIMP",
        .id = "GIMP.GIMP.3",
        .description = "Open-source raster image editor for photo retouching and design.",
        .domain = "gimp.org",
        .category = APPS_CAT_MEDIA,
    },
    {
        .name = "paint.net",
        .id = "dotPDN.PaintDotNet",
        .description = "Fast, intuitive layer-based image editor built for Windows.",
        .domain = "getpaint.net",
        .category = APPS_CAT_MEDIA,
    },
    {
        .name = "Blender",
        .id = "BlenderFoundation.Blender",
        .description = "Open-source 3D modeling, sculpting, rendering, and animation suite.",
        .domain = "blender.org",
        .category = APPS_CAT_MEDIA,
    },
    {
        .name = "Inkscape",
        .id = "Inkscape.Inkscape",
        .description = "Open-source SVG vector graphics editor.",
        .domain = "inkscape.org",
        .category = APPS_CAT_MEDIA,
    },
    {
        .name = "Spotify",
        .id = "Spotify.Spotify",
        .description = "Music and podcast streaming desktop client.",
        .domain = "spotify.com",
        .category = APPS_CAT_MEDIA,
    },
    {
        .name = "foobar2000",
        .id = "PeterPawlowski.foobar2000",
        .description = "Lightweight, modular audiophile music player for Windows.",
        .domain = "foobar2000.org",
        .category = APPS_CAT_MEDIA,
    },

    /* Communication */
    {
        .name = "Discord",
        .id = "Discord.Discord",
        .description = "Voice, video, and text communication for communities and teams.",
        .domain = "discord.com",
        .category = APPS_CAT_COMMUNICATION,
    },
    {
        .name = "Telegram Desktop",
        .id = "Telegram.TelegramDesktop",
        .description = "Fast native desktop messaging app with cloud sync.",
        .domain = "telegram.org",
        .category = APPS_CAT_COMMUNICATION,
    },
    {
        .name = "Signal",
        .id = "OpenWhisperSystems.Signal",
        .description = "End-to-end encrypted private messaging desktop client.",
        .domain = "signal.org",
        .category = APPS_CAT_COMMUNICATION,
    },
    {
        .name = "Slack",
        .id = "SlackTechnologies.Slack",
        .description = "Channel-based team messaging and collaboration workspace.",
        .domain = "slack.com",
        .category = APPS_CAT_COMMUNICATION,
    },
    {
        .name = "Zoom",
        .id = "Zoom.Zoom",
        .description = "Video conferencing, screen sharing, and online meetings.",
        .domain = "zoom.us",
        .category = APPS_CAT_COMMUNICATION,
    },
    {
        .name = "Mozilla Thunderbird",
        .id = "Mozilla.Thunderbird",
        .description = "Open-source email, calendar, and RSS desktop client.",
        .domain = "thunderbird.net",
        .category = APPS_CAT_COMMUNICATION,
    },

    /* Documents */
    {
        .name = "Obsidian",
        .id = "Obsidian.Obsidian",
        .description = "Local-first Markdown knowledge base and note-taking app.",
        .domain = "obsidian.md",
        .category = APPS_CAT_DOCUMENTS,
    },
    {
        .name = "LibreOffice",
        .id = "TheDocumentFoundation.LibreOffice",
        .description = "Free open-source office suite for documents, spreadsheets, and slides.",
        .domain = "libreoffice.org",
        .category = APPS_CAT_DOCUMENTS,
    },
    {
        .name = "SumatraPDF",
        .id = "SumatraPDF.SumatraPDF",
        .description = "Instant, lightweight reader for PDF, ePub, DjVu, and comic archives.",
        .domain = "sumatrapdfreader.org",
        .category = APPS_CAT_DOCUMENTS,
    },
    {
        .name = "Notion",
        .id = "Notion.Notion",
        .description = "All-in-one workspace for docs, wikis, and project tracking.",
        .domain = "notion.so",
        .category = APPS_CAT_DOCUMENTS,
    },
    {
        .name = "calibre",
        .id = "calibre.calibre",
        .description = "E-book library manager, converter, and viewer.",
        .domain = "calibre-ebook.com",
        .category = APPS_CAT_DOCUMENTS,
    },

    /* Gaming */
    {
        .name = "Steam",
        .id = "Valve.Steam",
        .description = "PC gaming storefront, library manager, and community platform.",
        .domain = "steampowered.com",
        .category = APPS_CAT_GAMING,
    },
    {
        .name = "Epic Games Launcher",
        .id = "EpicGames.EpicGamesLauncher",
        .description = "Epic Games Store client and Unreal Engine launcher.",
        .domain = "epicgames.com",
        .category = APPS_CAT_GAMING,
    },
    {
        .name = "Playnite",
        .id = "Playnite.Playnite",
        .description = "Open-source unified game library manager across storefronts.",
        .domain = "playnite.link",
        .category = APPS_CAT_GAMING,
    },
    {
        .name = "Prism Launcher",
        .id = "PrismLauncher.PrismLauncher",
        .description = "Open-source Minecraft launcher with modpack and instance management.",
        .domain = "prismlauncher.org",
        .category = APPS_CAT_GAMING,
    },
};

const apps_category_info *apps_catalog_category_info(apps_category cat) {
    if (cat < 0 || cat >= APPS_CAT_COUNT) return &k_categories[0];
    return &k_categories[cat];
}

size_t apps_catalog_count(void) {
    return sizeof k_catalog / sizeof k_catalog[0];
}

const apps_catalog_entry *apps_catalog_get(size_t index) {
    if (index >= apps_catalog_count()) return NULL;
    return &k_catalog[index];
}

const apps_catalog_entry *apps_catalog_find_by_id(const char *id) {
    if (!id || !id[0]) return NULL;
    size_t n = apps_catalog_count();
    for (size_t i = 0; i < n; ++i) {
        if (winget_str_eq_ci(k_catalog[i].id, id)) return &k_catalog[i];
    }
    return NULL;
}
