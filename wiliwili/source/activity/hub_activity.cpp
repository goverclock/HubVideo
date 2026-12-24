#include <borealis.hpp>
#include <borealis/core/task.hpp>

#include "utils/activity_helper.hpp"
#include "utils/config_helper.hpp"
#include "utils/hub_library.hpp"
#include "utils/hub_shelf_policy.hpp"
#include "utils/hub_media.hpp"
#include "utils/hub_block_cache.hpp"
#include "utils/hub_bluetooth.hpp"
#include "utils/hub_stream.hpp"
#include "utils/number_helper.hpp"
#include "view/auto_tab_frame.hpp"
#include "view/mpv_core.hpp"
#include "view/recycling_grid.hpp"
#include "view/svg_image.hpp"
#include "view/video_view.hpp"
#include "view/hub_reader.hpp"
#include <map>
#include <mutex>
#include <ctime>

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <set>
#include <string_view>
#include <utility>
#ifdef __SWITCH__
#include <switch.h>
#include <borealis/platforms/switch/switch_audio.hpp>
#endif

namespace {
using hub::Episode;
using hub::History;
using hub::WatchProgress;
namespace fs = std::filesystem;

class CacheWakeLock {
public:
    ~CacheWakeLock() { set(false); }

    void set(bool active) {
#ifdef __SWITCH__
        if (active == held) return;
        if (active) {
            if (R_FAILED(appletIsAutoSleepDisabled(&previous))) previous = false;
            if (R_FAILED(appletSetAutoSleepDisabled(true))) return;
        } else {
            if (R_FAILED(appletSetAutoSleepDisabled(previous))) return;
        }
        held = active;
#else
        (void)active;
#endif
    }

private:
    bool held = false;
    bool previous = false;
};

brls::Label* hubLabel(std::string text, float size) {
    auto* label = new brls::Label();
    label->setText(std::move(text));
    label->setFontSize(size);
    return label;
}

std::string watchLabel(const WatchProgress& progress) {
    if (progress.finished) return "已看完";
    if (progress.position <= 0) return "未观看";
    return "已看到 " + wiliwili::sec2Time(progress.position);
}

std::string cachePercent(std::uintmax_t bytes, std::uintmax_t total) {
    return fmt::format("{:.1f}%", total ? bytes * 100.0 / total : 0.0);
}

class DownloadSpeed {
public:
    std::string sample(std::uint64_t bytes) {
        const auto now = std::chrono::steady_clock::now();
        if (!samples.empty() && bytes < samples.back().second) samples.clear();
        samples.emplace_back(now, bytes);
        while (samples.size() > 1 && now - samples.front().first > std::chrono::seconds(9))
            samples.pop_front();
        const auto seconds = std::chrono::duration<double>(now - samples.front().first).count();
        if (seconds < 1) return "测速中";
        const auto rate = (bytes - samples.front().second) / seconds;
        if (rate < 1000000) return fmt::format("{:.0f} KB/s", rate / 1000);
        return fmt::format("{:.2f} MB/s", rate / 1000000);
    }

private:
    std::deque<std::pair<std::chrono::steady_clock::time_point, std::uint64_t>> samples;
};

class HubPlayback : public brls::Activity {
#ifdef __SWITCH__
    brls::SwitchPlaybackQuiet quiet;
#endif
public:
    bool usesDpadNavigation() const override { return false; }
    std::shared_ptr<hub::CacheTimeline> timeline = std::make_shared<hub::CacheTimeline>();

    HubPlayback(Episode episode, std::shared_ptr<History> history, bool restart, std::optional<hub::Media> source,
        fs::path cache, std::shared_ptr<hub::Download> download, std::string progressServer)
        : episode(std::move(episode)), history(std::move(history)), restart(restart), source(std::move(source)),
          cache(std::move(cache)), download(std::move(download)), progressServer(std::move(progressServer)) {}

    brls::View* createContentView() override {
        video = new VideoView();
        video->setHideHighlight(true);
        video->enableFullscreenNavigation();
        video->setCacheTimeline(timeline);
        return video;
    }

    void onContentAvailable() override {
        auto& player = MPVCore::instance();
        player.reset();
        player.setAspect(ProgramConfig::instance().getSettingItem(SettingItem::PLAYER_ASPECT, std::string{"-1"}));
        video->setTitle(episode.title);
        video->setOnlineCount("");
        if (auto* audience = video->getView("video/view/label/people"))
            audience->getParent()->setVisibility(brls::Visibility::GONE);
        video->hideDanmakuButton();
        video->hideDLNAButton();
        video->hideVideoQualityButton();
        video->hideVideoRelatedSetting();
        video->hideHistorySetting();
        video->hideHighlightLineSetting();
        video->hideSkipOpeningCreditsSetting();
        video->disableCloseOnEndOfFile();
        video->registerCommonActions(this);
        video->setFullscreenIcon(true);
        video->getFullscreenIcon()->getParent()->registerClickAction([this](brls::View*) {
            return close();
        });
        video->registerAction("返回片库", brls::ControllerButton::BUTTON_B, [this](brls::View*) {
            return close();
        }, false, false, brls::SOUND_BACK);
        events = MPV_E->subscribe([this](MpvEventEnum event) {
            if (event == MPV_LOADED) {
                loaded = true;
            } else if (event == UPDATE_PROGRESS) {
                auto& player = MPVCore::instance();
                position = static_cast<int>(std::max(0.0, player.getPlaybackTime()));
                duration = std::max(0, static_cast<int>(player.duration));
                if (duration) position = std::min(position, duration);
                if (std::chrono::steady_clock::now() - writtenAt >= std::chrono::seconds(15)) save();
            } else if (event == MPV_PAUSE) {
                save();
            } else if ((event == END_OF_FILE || event == MPV_FILE_ERROR) && !source && episode.source.empty()) {
                save();
                video->hideLoading();
                video->showOSD(false);
                video->setCenterHintText(loaded ? "已到缓存边界，联网后可继续缓存" : "缺少播放所需的数据，请联网继续缓存");
                video->showCenterHint();
            } else if (event == END_OF_FILE && loaded && duration > 0 && position >= duration - 2) {
                finished = true;
                save();
            } else if (event == MPV_FILE_ERROR) {
                video->hideLoading();
                video->showOSD(false);
                video->setCenterHintText("播放失败");
                video->showCenterHint();
            }
        });
        auto progress = history->get(episode.id);
        writtenAt = std::chrono::steady_clock::now();
        const auto position = restart ? 0 : progress.resumePosition();
        if (episode.source.empty()) {
#ifndef MPV_BUNDLE_DLL
            stream = hub::openPlayerStream(source, episode, cache, download);
            player.setUrl(stream->uri, "cache=yes,cache-pause-initial=no,demuxer-max-bytes=16MiB,start="
                + std::to_string(position));
#else
            player.setUrl(source->videoUrl(episode), source->playbackOptions(position));
#endif
        } else {
            video->setUrl(episode.source, position);
        }
        video->hideOSD();
    }

    void onPause() override { save(); }

    ~HubPlayback() override {
        if (!video) return;
        MPV_E->unsubscribe(events);
        save();
#ifndef MPV_BUNDLE_DLL
        if (stream) *stream->cancelled = true;
#endif
        video->stop();
    }

private:
    bool close() {
        if (video->isOSDLock()) {
            video->toggleOSD();
        } else {
            save();
            brls::Application::popActivity(brls::TransitionAnimation::NONE);
        }
        return true;
    }

    void save() {
        if (!loaded || (position == 0 && !finished)) return;
        writtenAt = std::chrono::steady_clock::now();
        const auto progressPosition = finished ? 0 : position;
        auto saved = history->get(episode.id);
        if (saved.position == progressPosition && saved.duration == duration && saved.finished == finished) return;
        auto updated = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        if (saved.updatedMs >= updated && saved.updatedMs - updated < 1000) updated = saved.updatedMs + 1;
        if (!history->update(episode.id, {progressPosition, duration, finished, updated},
                episode.relativePath.empty() ? episode.title : episode.relativePath, progressServer)) {
            brls::Logger::warning("HubVideo could not save playback progress");
        }
    }

    Episode episode;
    std::shared_ptr<History> history;
    bool restart;
    std::optional<hub::Media> source;
    fs::path cache;
    std::shared_ptr<hub::Download> download;
    std::string progressServer;
#ifndef MPV_BUNDLE_DLL
    std::shared_ptr<hub::StreamInput> stream;
#endif
    VideoView* video = nullptr;
    MPVEvent::Subscription events;
    std::chrono::steady_clock::time_point writtenAt;
    int position = 0;
    int duration = 0;
    bool loaded = false;
    bool finished = false;
};

enum class Section { Library, Album, Connection, Count };

class ShelfTab : public AutoSidebarItem {
public:
    brls::View* getDefaultFocus() override { return nullptr; }
};

void editConnectionValue(const std::string& title, const std::string& initial, bool secret,
    const std::function<void(std::string)>& setValue) {
#ifdef __SWITCH__
    SwkbdConfig keyboard;
    if (R_FAILED(swkbdCreate(&keyboard, 0))) return;
    if (secret) swkbdConfigMakePresetPassword(&keyboard);
    else swkbdConfigMakePresetDefault(&keyboard);
    swkbdConfigSetHeaderText(&keyboard, title.c_str());
    swkbdConfigSetBlurBackground(&keyboard, true);
    swkbdConfigSetStringLenMax(&keyboard, secret ? 180 : 512);
    if (!secret) swkbdConfigSetInitialText(&keyboard, initial.c_str());
    char input[513]{};
    const auto result = swkbdShow(&keyboard, input, sizeof(input));
    swkbdClose(&keyboard);
    if (R_SUCCEEDED(result)) setValue(input);
#else
    brls::Application::getImeManager()->openForText(setValue, title, "", secret ? 180 : 240,
        secret ? "" : initial);
#endif
}

struct ShelfEntry {
    std::string title;
    std::string detail;
    const char* icon;
    int progress = 0;
    std::function<void()> open;
    std::function<void()> restart;
    std::function<void()> cache;
    std::function<void()> remove;
    std::string cacheLabel;
    std::string openLabel = "打开";
    std::string episodeId;
    std::string cacheStatus;
};

class HubShelfCard : public RecyclingGridItem {
public:
    explicit HubShelfCard(bool setting = false) {
        auto theme = brls::Application::getTheme();
        setAxis(setting ? brls::Axis::ROW : brls::Axis::COLUMN);
        if (setting) setAlignItems(brls::AlignItems::CENTER);
        setPadding(setting ? 4 : 12, 18, setting ? 4 : 12, 18);
        setCornerRadius(8);
        setHighlightCornerRadius(8);
        setHideHighlightBackground(true);
        setBackgroundColor(theme["color/grey_1"]);

        auto* line = new brls::Box(brls::Axis::ROW);
        line->setAlignItems(brls::AlignItems::CENTER);
        icon = new SVGImage();
        icon->setWidth(23);
        icon->setHeight(23);
        icon->setMarginRight(10);
        line->addView(icon);
        title = hubLabel("", 23);
        if (setting) line->setWidth(320);
        else title->setGrow(1);
        title->setSingleLine(true);
        line->addView(title);
        addView(line);

        auto* footer = new brls::Box(brls::Axis::ROW);
        footer->setAlignItems(brls::AlignItems::CENTER);
        footer->setHeight(34);
        if (setting) {
            footer->setWidth(0);
            footer->setGrow(1);
        } else footer->setMarginTop(5);
        detail = hubLabel("", 17);
        detail->setSingleLine(true);
        detail->setGrow(1);
        detail->setTextColor(theme["font/grey"]);
        footer->addView(detail);
        option = new brls::Button();
        option->setStyle(&brls::BUTTONSTYLE_BORDERLESS);
        option->setHeight(32);
        option->setWidth(94);
        option->setFontSize(15);
        option->setFocusable(false);
        option->registerClickAction([this](brls::View*) {
            if (touchAction) touchAction();
            return true;
        });
        footer->addView(option);
        addView(footer);

        if (setting) return;
        track = new brls::Box(brls::Axis::ROW);
        track->setHeight(3);
        track->setMarginTop(5);
        track->setBackgroundColor(theme["color/line"]);
        watched = new brls::Box();
        watched->setBackgroundColor(theme["color/bilibili"]);
        track->addView(watched);
        addView(track);
    }

    void bind(const ShelfEntry& entry) {
        icon->setImageFromSVGFile(std::string(BRLS_RESOURCES) + entry.icon);
        title->setText(entry.title);
        updateDetail(entry);
        if (track) {
            track->setVisibility(entry.progress ? brls::Visibility::VISIBLE : brls::Visibility::INVISIBLE);
            watched->setWidthPercentage(entry.progress);
        }
        registerAction(entry.openLabel, brls::ControllerButton::BUTTON_A, [open = entry.open](brls::View*) {
            if (!open) return false;
            open();
            return true;
        }, false, false, brls::SOUND_CLICK);
        setActionAvailable(brls::ControllerButton::BUTTON_A, static_cast<bool>(entry.open));

        for (auto action : shortcuts) unregisterAction(action);
        shortcuts.clear();
        addShortcut("从头播放", brls::ControllerButton::BUTTON_Y, entry.restart);
        addShortcut(entry.cacheLabel, brls::ControllerButton::BUTTON_X, entry.cache);
        addShortcut("删除缓存", brls::ControllerButton::BUTTON_BACK, entry.remove);
        touchAction = entry.cache ? entry.cache : entry.remove;
        option->setText(entry.cache ? entry.cacheLabel : "删除缓存");
        option->setVisibility(touchAction ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
    }

    void updateDetail(const ShelfEntry& entry) {
        detail->setText(entry.cacheStatus.empty() ? entry.detail : entry.detail + "   ·   " + entry.cacheStatus);
    }

private:
    void addShortcut(const std::string& title, brls::ControllerButton key, const std::function<void()>& action) {
        if (action) shortcuts.push_back(registerAction(title, key, [action](brls::View*) {
            action();
            return true;
        }, false, false, brls::SOUND_CLICK));
    }

    SVGImage* icon = nullptr;
    brls::Label* title = nullptr;
    brls::Label* detail = nullptr;
    brls::Button* option = nullptr;
    brls::Box* track = nullptr;
    brls::Box* watched = nullptr;
    std::function<void()> touchAction;
    std::vector<brls::ActionIdentifier> shortcuts;
};

class HubShelfGrid : public RecyclingGridDataSource {
public:
    explicit HubShelfGrid(std::vector<ShelfEntry> entries) : entries(std::move(entries)) {}

    size_t getItemCount() override { return entries.size(); }
    void clearData() override { entries.clear(); }

    RecyclingGridItem* cellForRow(RecyclingGrid* grid, size_t index) override {
        auto* card = static_cast<HubShelfCard*>(grid->dequeueReusableCell("HubCard"));
        card->bind(entries[index]);
        return card;
    }

    void updateCache(RecyclingGrid* grid, const std::string& id, const std::string& status) {
        auto entry = std::find_if(entries.begin(), entries.end(), [&id](const ShelfEntry& item) {
            return item.episodeId == id;
        });
        if (entry == entries.end() || entry->cacheStatus == status) return;

        entry->cacheStatus = status;
        auto* card = static_cast<HubShelfCard*>(grid->getGridItemByIndex(entry - entries.begin()));
        if (card) card->updateDetail(*entry);
    }

private:
    std::vector<ShelfEntry> entries;
};

class HubShelfPage : public AttachedView {
public:
    explicit HubShelfPage(Section section) {
        auto theme = brls::Application::getTheme();
        setHideHighlight(true);
        setAxis(brls::Axis::COLUMN);
        auto* context = new brls::Box(brls::Axis::ROW);
        context->setAlignItems(brls::AlignItems::CENTER);
        context->setPadding(12, 34, 7, 34);
        heading = hubLabel("", 24);
        heading->setSingleLine(true);
        heading->setShrink(1);
        heading->setMarginRight(14);
        context->addView(heading);
        status = hubLabel("", 17);
        status->setSingleLine(true);
        status->setShrink(1);
        status->setTextColor(theme["font/grey"]);
        status->setVisibility(brls::Visibility::GONE);
        context->addView(status);
        if (section==Section::Library) {
            auto* space=new brls::Box();
            space->setGrow(1);
            context->addView(space);
            albumSummary=hubLabel("",17);
            albumSummary->setSingleLine(true);
            albumSummary->setMarginLeft(12);
            albumSummary->setTextColor(theme["color/bilibili"]);
            context->addView(albumSummary);
        }
        addView(context);

        transfer = hubLabel("", 16);
        transfer->setMarginLeft(34);
        transfer->setMarginBottom(5);
        transfer->setTextColor(theme["font/grey"]);
        transfer->setVisibility(brls::Visibility::GONE);
        addView(transfer);

        if (section==Section::Album) {
            setFocusable(true);
            auto* panel=new brls::Box(brls::Axis::COLUMN);
            panel->setGrow(1);
            panel->setHeight(0);
            panel->setPadding(4,34,12,34);
            auto* track=new brls::Box(brls::Axis::ROW);
            track->setHeight(5);
            track->setBackgroundColor(theme["color/line"]);
            track->setMarginBottom(12);
            albumBar=new brls::Box();
            albumBar->setBackgroundColor(theme["color/bilibili"]);
            albumBar->setWidthPercentage(0);
            track->addView(albumBar);
            panel->addView(track);
            const char* labels[]={"系统相册","存储位置","本轮结果","上传数据","当前任务"};
            for (size_t i=0;i<albumRows.size();++i) {
                auto* line=new brls::Box(brls::Axis::ROW);
                line->setAlignItems(brls::AlignItems::CENTER);
                line->setBackgroundColor(theme["color/grey_1"]);
                line->setCornerRadius(8);
                line->setHeight(0);
                line->setGrow(1);
                line->setMarginBottom(8);
                line->setPadding(0,20,0,20);
                auto* title=hubLabel(labels[i],21);
                title->setWidth(184);
                line->addView(title);
                auto* value=albumRows[i]=hubLabel("",19);
                value->setSingleLine(true);
                value->setWidth(0);
                value->setGrow(1);
                line->addView(value);
                panel->addView(line);
            }
            auto* footer=hubLabel("HubShare / SwitchGallery     ·     每轮结束 1 分钟后再检查     ·     ZR 立即同步",16);
            footer->setTextColor(theme["font/grey"]);
            panel->addView(footer);
            addView(panel);
            return;
        }

        if (section == Section::Connection) {
            auto* fields = new brls::Box(brls::Axis::COLUMN);
            fields->setHeight(0);
            fields->setGrow(1);
            fields->setPadding(7, 34, 12, 34);
            for (auto*& card : connectionCards) {
                card = new HubShelfCard(true);
                card->setHeight(0);
                card->setGrow(1);
                card->setMaxHeight(80);
                card->setMarginBottom(8);
                fields->addView(card);
            }
            addView(fields);
            return;
        }

        grid = new RecyclingGrid();
        grid->setGrow(1);
        grid->spanCount = 3;
        grid->estimatedRowHeight = 108;
        grid->estimatedRowSpace = 14;
        grid->setPadding(7, 34, 10, 34);
        grid->registerCell("HubCard", [] { return new HubShelfCard(); });
        addView(grid);
    }

    brls::View* getDefaultFocus() override {
        if (parking || albumBar) return this;
        if (connectionCards.front()) return connectionCards.front();
        if (grid) if (auto* cell=grid->getDefaultFocus()) return cell;
        return this;
    }

    bool parking=false;
    brls::Label* albumSummary=nullptr;
    brls::Box* albumBar=nullptr;
    std::array<brls::Label*,5> albumRows{};
    void showStatus(const std::string& message) {
        status->setText(message);
        status->setVisibility(message.empty() ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
    }

    brls::Label* heading = nullptr;
    brls::Label* status = nullptr;
    brls::Label* transfer = nullptr;
    RecyclingGrid* grid = nullptr;
    std::array<HubShelfCard*, 5> connectionCards{};
};

class ShelfUpdates : public brls::RepeatingTask {
public:
    explicit ShelfUpdates(std::function<void()> update)
        : brls::RepeatingTask(250), update(std::move(update)) {}
    void run() override { update(); }
private:
    std::function<void()> update;
};

class HubShelf : public brls::Activity {
public:
    HubShelf()
        : root(fs::u8path(ProgramConfig::instance().getConfigDir())), history(std::make_shared<History>(root / "history.json")),
          updates([this] { collectUpdates(); }) {}

    ~HubShelf() override {
        updates.stop();
        stopScreenshots = true;
        if (screenshots.valid()) screenshots.wait();
        if (downloadState) downloadState->paused = true;
        if (cacheRequest.valid()) cacheRequest.wait();
        if (catalogRequest.valid()) catalogRequest.wait();
        if (connectionRequest.valid()) connectionRequest.wait();
        if (syncRequest.valid()) syncRequest.wait();
        benchmarkCancelled = true;
        if (benchmarkRequest.valid()) benchmarkRequest.wait();
    }

    brls::View* createContentView() override {
        tabs = new AutoTabFrame();
        tabs->setSideBarPosition(AutoTabBarPosition::TOP);
        tabs->getSidebar()->setHeight(68);
        tabs->setItemActiveTextColor(brls::Application::getTheme()["color/bilibili"]);
        addSection("我的片库", Section::Library);
        addSection("相册同步", Section::Album);
        addSection("连接设置", Section::Connection);
        tabs->setTabChangedAction([this](size_t index) {
            section = static_cast<Section>(index);
            folder.clear();
            autoFolder = true;
            if (section == Section::Connection && !connectionDraft) {
                try {
                    connectionDraft = hub::MediaSettings::load(root / "media-api.json");
                } catch (const std::exception&) {
                    connectionMessage = "原配置无法读取，请填写新的连接";
                }
                if (!connectionDraft) connectionDraft.emplace();
            }
            render(true);
        });

        auto* frame = new brls::AppletFrame(tabs);
        frame->setTitle("HubVideo");
        frame->setIcon(std::string(BRLS_RESOURCES) + "hub/icon.jpg");
        frame->getFooter()->setCompact(true);
        return frame;
    }

    void onContentAvailable() override {
        episodes = hub::savedCatalog(root / "catalog.json");
        loadBenchmarkResults();
        registerAction("", brls::BUTTON_B, [this](brls::View*) { return backFolder(); },
                       true, false, brls::SOUND_NONE);
        registerAction("上一栏", brls::ControllerButton::BUTTON_LB, [this](brls::View*) {
            switchSection(-1);
            return true;
        }, false, false, brls::SOUND_CLICK);
        registerAction("下一栏", brls::ControllerButton::BUTTON_RB, [this](brls::View*) {
            switchSection(1);
            return true;
        }, false, false, brls::SOUND_CLICK);
        registerAction("刷新片库", brls::ControllerButton::BUTTON_RT, [this](brls::View*) {
            if (section == Section::Connection) return false;
            nextScreenshots = {};
            if (section==Section::Album) {
                if (screenshots.valid()) brls::Application::notify("相册同步正在进行");
                else collectScreenshots();
            } else reload();
            return true;
        }, true, false, brls::SOUND_CLICK);
        registerAction("退出", brls::ControllerButton::BUTTON_START, [this](brls::View*) {
            if (bluetooth.cycling()) {
                brls::Application::notify("请等待蓝牙重置完成");
                return true;
            }
            brls::Application::quit();
            return true;
        }, true, false, brls::SOUND_BACK);
        reload();
        updates.start();
    }

    void onResume() override {
        if (reading) {
            reading = false;
            brls::sync([this] { render(false); });
        }
        if (played) {
            played = false;
            timeline.reset();
            nextProgressPull = {};
            brls::sync([this] { render(false); });
        }
    }

private:
    void switchSection(int step) {
        constexpr int count=static_cast<int>(Section::Count);
        tabs->selectContent((static_cast<int>(section)+step+count)%count);
    }

    void addSection(const std::string& name, Section target) {
        auto* tab = new ShelfTab();
        tab->setFocusable(false);
        tab->setTabStyle(AutoTabBarStyle::ACCENT);
        tab->setLabel(name);
        tabs->addTab(tab, [target] { return new HubShelfPage(target); });
    }

    HubShelfPage* page() const { return static_cast<HubShelfPage*>(tabs->getActiveTab()); }

    void showTransfer(std::string message) {
        if (transferMessage == message) return;
        transferMessage = std::move(message);
        auto* label = page()->transfer;
        label->setText(transferMessage);
        label->setVisibility(transferMessage.empty() ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
    }

    void testConnection() {
        if (connectionRequest.valid()) return;
        try {
            testedMedia = hub::Media::fromSettings(*connectionDraft);
        } catch (const std::exception&) {
            connectionMessage = "请填写有效的 HTTPS 地址和媒体密钥";
            render(false);
            return;
        }
        connectionMessage = "正在验证片库连接…";
        connectionRequest = std::async(std::launch::async, [api = *testedMedia] { return api.videos(); });
        render(false);
    }

    void collectConnection() {
        if (!ready(connectionRequest) || catalogRequest.valid()) return;
        try {
            auto videos = connectionRequest.get();
            if (connectionDraft->save(root / "media-api.json")) {
                media = std::move(testedMedia);
                directories.clear();
                refreshProgressEndpoint();
                episodes = std::move(videos);
                hub::saveCatalog(root / "catalog.json", episodes);
                notice.clear();
                connectionMessage = "连接成功，设置已保存";
            } else {
                connectionMessage = "连接成功，但无法写入 SD 卡";
            }
        } catch (const std::exception& error) {
            connectionMessage = std::string_view(error.what()) == "媒体密钥无效"
                ? "媒体密钥无效，原设置已保留" : "连接测试失败，原设置已保留";
        }
        testedMedia.reset();
        if (!played) render(false);
    }

    std::array<ShelfEntry, 5> connectionEntries() {
        auto& draft = *connectionDraft;
        ShelfEntry address{"HTTPS 接口地址", draft.baseUrl.empty() ? "尚未填写" : draft.baseUrl, "svg/ico-setting.svg"};
        ShelfEntry key{"媒体密钥", draft.apiKey.empty() ? "尚未填写" : "已填写", "svg/ico-setting.svg"};
        ShelfEntry save{"测试并保存", "连接成功后保存", "svg/ico-setting.svg"};
        ShelfEntry speed{"视频缓存测速", benchmarkRequest.valid() ? "正在测速 · 按 A 停止" :
            "比较单路、双路和 cpolar 中转", "svg/ico-setting.svg"};
        speed.open = [this] { brls::sync([this] { benchmarkMenu(); }); };
        ShelfEntry audio{"蓝牙音频自动连接", bluetooth.detail(), "svg/bpx-svg-sprite-volume.svg"};
        audio.open = [this] { bluetooth.requestList(); };
        if (!connectionRequest.valid()) {
            address.open = [this] { brls::sync([this] {
                editConnectionValue("HubShare HTTPS 接口", connectionDraft->baseUrl, false, [this](std::string value) {
                    if (connectionDraft->baseUrl != value) connectionDraft->apiKey.clear();
                    connectionDraft->baseUrl = std::move(value);
                    connectionMessage.clear();
                    render(false);
                });
            }); };
            key.open = [this] { brls::sync([this] {
                editConnectionValue("HubShare 媒体密钥", "", true, [this](std::string value) {
                    connectionDraft->apiKey = std::move(value);
                    connectionMessage.clear();
                    render(false);
                });
            }); };
            save.open = [this] { brls::sync([this] { testConnection(); }); };
        }
        return {std::move(address), std::move(key), std::move(save), std::move(speed), std::move(audio)};
    }

    void updateBluetooth() {
        hub::BluetoothAudio::Query list;
        bool showList = false;
        const bool changed = bluetooth.update(list, showList);
        if (bluetooth.takeFailureNotice()) brls::Application::notify("蓝牙连接失败");
        if (played || section != Section::Connection) return;
        if (changed) render(false);
        if (!showList) return;
        const auto stack = brls::Application::getActivitiesStack();
        if (stack.empty() || stack.back() != this) return;
        std::vector<std::string> labels{"关闭自动连接"};
        const bool canReconnect = std::any_of(list.devices.begin(), list.devices.end(),
            [this](const auto& device) { return device.id == bluetooth.selection(); });
        if (canReconnect) {
            labels.emplace_back("断开并重连已选设备");
            labels.emplace_back("重置蓝牙并重新连接");
        }
        int current = 0;
        for (const auto& device : list.devices) {
            if (device.id == bluetooth.selection()) current = static_cast<int>(labels.size());
            const bool duplicate = std::count_if(list.devices.begin(), list.devices.end(),
                [&](const auto& other) { return other.name == device.name; }) > 1;
            labels.push_back(duplicate ? device.name + " · " + device.id.substr(8) : device.name);
        }
        auto title = list.status == hub::BluetoothAudio::Status::Unavailable ? "蓝牙服务不可用" :
            list.devices.empty() ? "请先在系统设置中配对蓝牙音频设备" : "启动和唤醒时自动连接";
        auto* menu = new brls::Dropdown(title, std::move(labels), [](int) {}, current,
            [this, canReconnect, devices = std::move(list.devices)](int selected) {
                if (selected < 0) return;
                if (canReconnect && selected == 1) {
                    brls::sync([this] {
                        bluetooth.reconnect();
                        if (!played && section == Section::Connection) render(false);
                    });
                    return;
                }
                if (canReconnect && selected == 2) {
                    brls::sync([this] {
                        auto* dialog = new brls::Dialog("重置蓝牙会暂时断开所有无线手柄和蓝牙音频。请接好 Joy-Con 或准备使用触屏。重置期间请勿休眠或退出。");
                        dialog->addButton("取消", [] {});
                        dialog->addButton("重置并重连", [this] {
                            bluetooth.resetRadio();
                            if (!played && section == Section::Connection) render(false);
                        });
                        dialog->open();
                    });
                    return;
                }
                const auto index = selected - 1 - (canReconnect ? 2 : 0);
                if (selected && (index < 0 || static_cast<size_t>(index) >= devices.size())) return;
                const auto device = selected ? devices[index] : hub::BluetoothAudio::Device{};
                brls::sync([this, device] {
                    if (!bluetooth.choose(device)) brls::Application::notify("无法保存蓝牙音频设置");
                    if (!played && section == Section::Connection) render(false);
                });
            });
        brls::Application::pushActivity(new brls::Activity(menu));
    }

    void benchmarkMenu() {
        if (benchmarkRequest.valid()) {
            benchmarkCancelled = true;
            return;
        }
        if (downloadState || played) {
            brls::Application::notify("请先暂停缓存，或退出播放后再测速");
            return;
        }
        std::vector<std::string> options;
        std::vector<std::vector<hub::CacheBenchmark>> choices;
        if (progressMedia) {
            using Mode = hub::CacheBenchmark;
            options = {"全部测速", "单路直连", "双路并行", "cpolar 中转"};
            choices = {{Mode::Single, Mode::Pair, Mode::Relay}, {Mode::Single}, {Mode::Pair}, {Mode::Relay}};
        }
        if (media && media->isHotspot()) {
            options.push_back("热点局域网");
            choices.push_back({hub::CacheBenchmark::Hotspot});
        }
        if (!benchmarkResults.empty()) options.push_back("查看上次结果");
        if (options.empty()) {
            brls::Application::notify("请先连接片库");
            return;
        }
        auto* menu = new brls::Dropdown("视频缓存测速", std::move(options), [](int) {}, 0,
            [this, choices = std::move(choices)](int selected) {
                if (selected < 0) return;
                const auto index = static_cast<std::size_t>(selected);
                brls::sync([this, choices, index] {
                    if (index < choices.size()) startBenchmark(choices[index]);
                    else showBenchmarkResults();
                });
            });
        brls::Application::pushActivity(new brls::Activity(menu));
    }

    void startBenchmark(const std::vector<hub::CacheBenchmark>& modes) {
        if (benchmarkRequest.valid() || downloadState || played || modes.empty()) return;
        const Episode* sample = nullptr;
        for (const auto& episode : episodes) {
            if (hub::remoteId(episode.id) && episode.size && (!sample || episode.size > sample->size)) sample = &episode;
        }
        if (!sample) {
            brls::Application::notify("片库里没有可测速的原片");
            return;
        }
        auto api = modes.front() == hub::CacheBenchmark::Hotspot ? media : progressMedia;
        if (!api) return;
        std::string network = "当前网络";
#ifdef __SWITCH__
        NifmInternetConnectionType connection{};
        NifmInternetConnectionStatus status{};
        u32 strength = 0;
        if (R_SUCCEEDED(nifmGetInternetConnectionStatus(&connection, &strength, &status)))
            network = connection == NifmInternetConnectionType_WiFi ? "Wi-Fi" : "有线网络";
#endif
        benchmarkCancelled = false;
        benchmarkNetwork = hub::Media::networkAddress();
        nextBenchmarkCheck = {};
        wakeLock.set(true);
        benchmarkRequest = std::async(std::launch::async,
            [this, api = *api, sample = *sample, modes, network = std::move(network), directory = root] {
                std::vector<std::string> results;
                for (const auto mode : modes) {
                    if (benchmarkCancelled) break;
                    try {
                        results.push_back(api.benchmark(sample, mode, directory / "benchmark", benchmarkCancelled));
                    } catch (const std::exception& error) {
                        if (!benchmarkCancelled)
                            results.push_back(std::string(hub::benchmarkLabel(mode)) + "\n" + error.what());
                    }
                }
                if (!results.empty()) {
                    std::ofstream report(directory / "cache-benchmark.txt", std::ios::trunc);
                    report << "HubVideo 2.3.0 · " << sample.title << " · " << network << '\n';
                    for (const auto& entry : results) report << '\n' << entry << '\n';
                }
                return results;
            });
        render(false);
    }

    void loadBenchmarkResults() {
        std::ifstream input(root / "cache-benchmark.txt");
        std::string line, result;
        if (!std::getline(input, line) || (line.rfind("HubVideo ", 0) != 0 && line.rfind("Hub Video ", 0) != 0)) return;
        while (std::getline(input, line) && benchmarkResults.size() < 4) {
            if (line.empty()) {
                if (!result.empty()) benchmarkResults.push_back(std::exchange(result, {}));
            } else {
                if (!result.empty()) result += '\n';
                result += line;
            }
        }
        if (!result.empty()) benchmarkResults.push_back(std::move(result));
    }

    void showBenchmarkResults() {
        if (benchmarkResults.empty()) return;
        std::vector<std::string> labels;
        for (const auto& result : benchmarkResults) labels.push_back(result.substr(0, result.find('\n')));
        auto* menu = new brls::Dropdown("测速结果", std::move(labels), [](int) {}, 0, [this](int selected) {
            if (selected < 0 || static_cast<std::size_t>(selected) >= benchmarkResults.size()) return;
            const auto result = benchmarkResults[selected];
            brls::sync([result] {
                auto* message = new brls::Dialog(result);
                message->addButton("关闭", [] {});
                message->open();
            });
        });
        brls::Application::pushActivity(new brls::Activity(menu));
    }

    void collectBenchmark() {
        if (!benchmarkRequest.valid()) return;
        const auto now = std::chrono::steady_clock::now();
        if (now >= nextBenchmarkCheck) {
            nextBenchmarkCheck = now + std::chrono::seconds(1);
            if (benchmarkNetwork != hub::Media::networkAddress()) benchmarkCancelled = true;
        }
        if (!ready(benchmarkRequest)) return;
        const bool cancelled = benchmarkCancelled;
        try {
            auto results = benchmarkRequest.get();
            if (!results.empty()) benchmarkResults = std::move(results);
        } catch (const std::exception&) {
            brls::Application::notify("测速未完成");
        }
        wakeLock.set(bool(downloadState));
        render(false);
        if (cancelled) brls::Application::notify("测速已停止");
        else if (section == Section::Connection) showBenchmarkResults();
        else brls::Application::notify("测速完成，可在连接设置查看");
    }

    using Catalog = std::pair<hub::Media, std::vector<Episode>>;

    void reload() {
        if (catalogRequest.valid()) return;
        refreshProgressEndpoint();
        lastNetwork = hub::Media::networkAddress();
        notice = "正在连接片库…";
        if (episodes.empty()) episodes = hub::savedCatalog(root / "catalog.json");
        catalogRequest = std::async(std::launch::async, [directory = root]() -> Catalog {
            try {
                if (auto local = hub::Media::loadHotspot(directory / "hotspot.json"))
                    return {*local, local->videos()};
            } catch (const std::exception&) {
                // Unreachable or unpaired hotspot. The online API can still work on this network.
            }
            if (auto online = hub::Media::load(directory / "media-api.json"))
                return {*online, online->videos()};
            throw std::runtime_error("请设置媒体连接或配对电脑热点");
        });
        render(false);
    }


    template<class T>
    static bool ready(const std::future<T>& pending) {
        return pending.valid() && pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }

    void refreshProgressEndpoint() {
        try {
            progressMedia = hub::Media::load(root / "media-api.json");
        } catch (const std::exception&) {
            progressMedia.reset();
        }
        nextProgressAttempt = nextProgressPull = {};
    }

    struct ProgressSync {
        std::string server;
        std::vector<hub::ProgressEntry> sent;
        std::vector<hub::ProgressEntry> remote;
    };

    void syncProgress() {
        using namespace std::chrono;
        const auto now = steady_clock::now();
        if (ready(syncRequest)) {
            try {
                auto result = syncRequest.get();
                if (progressMedia && result.server == progressMedia->serverUrl()) {
                    if (!result.sent.empty() && !history->acknowledge(result.server, result.sent))
                        nextProgressAttempt = now + seconds(20);
                    if (!result.remote.empty() && history->merge(result.remote) && !played) render(false);
                }
            } catch (const std::exception&) {
                nextProgressAttempt = now + seconds(30);
            }
        }
        if (!progressMedia || syncRequest.valid() || now < nextProgressAttempt) return;
        auto pending = history->pending(progressMedia->serverUrl());
        if (pending.empty() && (played || now < nextProgressPull)) return;
        if (pending.empty()) nextProgressPull = now + seconds(15);
        nextProgressAttempt = now + seconds(3);
        syncRequest = std::async(std::launch::async,
            [api = *progressMedia, pending = std::move(pending)]() mutable {
                ProgressSync result;
                result.server = api.serverUrl();
                if (pending.empty()) result.remote = api.watchProgress();
                else {
                    api.uploadProgress(pending);
                    result.sent = std::move(pending);
                }
                return result;
            });
    }


    void updateAlbumView() {
        if (played || reading || section==Section::Connection) return;
        auto* current=page();
        if (!current) return;
        const auto& p=albumDisplay;
        auto message=screenshots.valid() ? "相册同步 · "+p.phase : screenshotStatus;
        if (current->albumSummary) {
            current->albumSummary->setText(message);
            return;
        }
        if (!current->albumBar) return;
        current->showStatus(message+(p.total() ? fmt::format("      已备份 {} / {} 项",p.sent+p.skipped,p.total()) : ""));
        current->albumBar->setWidthPercentage(p.percent());
        auto& rows=current->albumRows;
        if (!p.total() && p.phase!="正在比对文件") {
            for (size_t i=0;i<4;i++) rows[i]->setText("—");
            rows[4]->setText(screenshots.valid() ? p.phase : screenshotStatus);
            return;
        }
        rows[0]->setText(fmt::format("截图 {} 张     录像 {} 段",p.photos,p.movies));
        rows[1]->setText(fmt::format("机身 {} 项     SD 卡 {} 项",p.internal,p.sd));
        rows[2]->setText(fmt::format("新增 {}     已有 {}     失败 {}     待处理 {}",p.sent,p.skipped,p.failed,p.total()-p.done()));
        rows[3]->setText(fmt::format("{:.2f} MB     {}",p.bytes/1000000.0,albumRate));
        rows[4]->setText(!p.detail.empty() ? p.detail : p.scanErrors ? "部分存储无法读取，请检查 SD 卡" :
            p.failed ? "文件读取或写入失败，请检查剩余空间及同名文件" : screenshots.valid() ? p.phase : screenshotStatus);
    }

    void collectScreenshots() {
#ifdef __SWITCH__
        bool changed=false;
        if (screenshots.valid()) {
            std::lock_guard<std::mutex> lock(albumMutex);
            if (albumDirty) {
                albumDisplay=albumPending;
                albumDirty=false;
                changed=true;
            }
        }
        if (ready(screenshots)) {
            try { screenshotStatus = screenshots.get(); }
            catch (...) { screenshotStatus = "相册同步中断，稍后重试"; }
            albumDisplay=albumPending;
            albumRate="本轮累计";
            std::time_t when=std::time(nullptr);
            char stamp[8]{};
            if (auto* time=std::localtime(&when)) std::strftime(stamp,sizeof(stamp),"%H:%M",time);
            screenshotStatus+="  "+std::string(stamp);
            changed=true;
            nextScreenshots = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        }
        if (!played && !reading && !screenshots.valid() && std::chrono::steady_clock::now() >= nextScreenshots) {
            albumDisplay=albumPending=hub::AlbumProgress{};
            albumDirty=false;
            albumSpeed=DownloadSpeed{};
            albumRate="等待传输";
            changed=true;
            screenshots = std::async(std::launch::async, [this, directory=root] {
                return hub::syncScreenshots(directory, stopScreenshots, [this](const hub::AlbumProgress& progress){
                    std::lock_guard<std::mutex> lock(albumMutex);
                    albumPending=progress;
                    albumDirty=true;
                });
            });
        }
        if (screenshots.valid() && !albumDisplay.detail.empty()) {
            albumRate=albumSpeed.sample(albumDisplay.bytes);
            changed=true;
        }
        if (changed) updateAlbumView();
#endif
    }

    void collectUpdates() {
        collectScreenshots();
        if (auto current = timeline.lock()) {
            if (!current->complete && downloadState && downloading.id == playingId)
                downloadState->copyRanges(downloading.size, current->disk);
            const auto& player = MPVCore::instance();
            current->update(player.bufferedSeconds, player.duration);
        }
        updateBluetooth();
        collectBenchmark();
        syncProgress();
        const auto now = std::chrono::steady_clock::now();
        if (!played && !catalogRequest.valid() && now >= nextNetworkCheck) {
            nextNetworkCheck = now + std::chrono::seconds(2);
            if (lastNetwork != hub::Media::networkAddress()) reload();
        }
        if (ready(catalogRequest)) {
            directories.clear();
            try {
                auto [selectedMedia, videos] = catalogRequest.get();
                media = std::move(selectedMedia);
                episodes = std::move(videos);
                hub::saveCatalog(root / "catalog.json", episodes);
                notice.clear();
            } catch (const std::exception&) {
                media.reset();
                auto local = hub::localLibrary(root / "media");
                episodes = hub::savedCatalog(root / "catalog.json");
                episodes.insert(episodes.end(), local.begin(), local.end());
                notice = "片库离线 · 可播放已缓存的片段";
            }
            if (!played) render(false);
        }
        collectConnection();
        if (!played && !reading && section == Section::Library) {
            for (const auto& pair : directories) {
                if (pair.second->done && !pair.second->displayed &&
                    (pair.first == folder || (autoFolder && pair.first.empty()))) {
                    render(false);
                    break;
                }
            }
        }
        if (!downloadState) {
            if (!catalogRequest.valid()) startNextDownload();
            if (!downloadState) return;
        }
        if (ready(cacheRequest)) {
            bool done = false;
            try {
                done = cacheRequest.get();
            } catch (const std::exception&) {
            }
            showTransfer(done ? "已缓存 · " + downloading.title
                : (downloadState->paused ? "已暂停 · " : "缓存未完成 · ") + downloading.title);
            const bool failed = !done && !downloadState->paused;
            if (downloading.id == playingId) {
                if (auto current = timeline.lock()) {
                    current->complete = done;
                    if (!done && downloadState->verifying) current->disk.clear();
                }
            }
            downloadState.reset();
            if (failed && !downloadQueue.empty() && !played)
                brls::Application::notify("缓存未完成 · " + downloading.title);
            if (!catalogRequest.valid()) startNextDownload();
            wakeLock.set(bool(downloadState) || benchmarkRequest.valid());
            if (!played) render(false);
            return;
        }

        const bool hold = cacheSleep.keepAwake(now, downloadState->networkBytes.load(),
            downloadState->received.load(), downloadState->verifying.load());
        wakeLock.set(hold || benchmarkRequest.valid());
        activeCacheBytes = std::max(activeCacheBytes,
            std::min(downloading.size, downloadState->bytes.load() + downloadState->tailBytes.load()));
        const auto percent = cachePercent(activeCacheBytes, downloading.size);
        if (auto* grid = page()->grid) {
            if (auto* data = static_cast<HubShelfGrid*>(grid->getDataSource()))
                data->updateCache(grid, downloading.id, "已缓存 " + percent);
        }

        if (!hold) {
            showTransfer("缓存停滞已满 5 分钟 · 允许自动休眠 · " + downloading.title);
        } else if (downloadState->verifying) {
            showTransfer("正在校验原片 · " + downloading.title + " · " + percent);
        } else if (downloadState->indexing) {
            showTransfer("正在预取片尾索引 · " + downloading.title + " · " + percent + "   ·   "
                + downloadSpeed.sample(downloadState->networkBytes));
        } else {
            const auto route = downloadState->route.load();
            const auto lanes = downloadState->lanes.load();
            std::string connection = route == hub::Download::Route::Direct ?
                (lanes == hub::Download::Lanes::Pair ? "电脑直连 · 双连接并行" :
                 lanes == hub::Download::Lanes::Opening ? "电脑直连 · 尝试并行" : "电脑直连")
                : route == hub::Download::Route::Hotspot ? "热点局域网直传"
                : route == hub::Download::Route::Relay ? "HTTPS 转发"
                : route == hub::Download::Route::Retrying ? "等待重新连接" : "正在连接电脑";
            if (route == hub::Download::Route::Retrying || route == hub::Download::Route::Relay) {
                const auto retries = downloadState->retries.load();
                const auto code = downloadState->relayStatus.load();
                const auto signal = downloadState->signalStatus.load();
                if (retries) {
                    connection += fmt::format(" · 重试 {}", retries);
                    if (code >= 400) connection += fmt::format(" · HTTP {}", code);
                    else if (code == -42 || code == -28) connection += " · 收包超时";
                    else if (code < 0) connection += fmt::format(" · 网络错误 {}", -code);
                } else if (signal >= 400) connection += fmt::format(" · 直连 HTTP {}", signal);
            }
            const auto network = downloadSpeed.sample(downloadState->networkBytes);
            const auto saved = savedSpeed.sample(downloadState->received);
            showTransfer(fmt::format("{} · {}  {:.0f}/{:.0f} MB · 收 {} · 存 {} · {}",
                downloading.title, percent,
                activeCacheBytes / 1000000.0, downloading.size / 1000000.0,
                network, saved, connection));
        }
    }

    fs::path cachePath(const Episode& episode) const {
        return root / "cache" / (episode.id + episode.extension());
    }

    bool cached(const Episode& episode) const {
        if (!hub::remoteId(episode.id)) return false;
        std::error_code error;
        auto size = fs::file_size(cachePath(episode), error);
        return !error && size == episode.size;
    }

    std::uintmax_t partialCacheBytes(const Episode& episode) const {
        if (!hub::remoteId(episode.id)) return 0;
        const auto target = cachePath(episode);
        const auto partial = hub::cachedBodySize(target, episode.size);
        return partial + std::min(episode.size - partial, hub::cachedTailSize(target, episode.size));
    }

    auto queuedDownload(const std::string& id) {
        return std::find_if(downloadQueue.begin(), downloadQueue.end(),
            [&](const Episode& episode) { return episode.id == id; });
    }

    void toggleCache(const Episode& episode) {
        if (benchmarkRequest.valid()) {
            brls::Application::notify("请先停止测速");
            return;
        }
        if (downloadState && downloading.id == episode.id) {
            downloadState->paused = true;
            return;
        }
        const auto queued = queuedDownload(episode.id);
        if (queued != downloadQueue.end()) downloadQueue.erase(queued);
        else if (media && !cached(episode)) downloadQueue.push_back(episode);
        if (!catalogRequest.valid()) startNextDownload();
        brls::sync([this] { if (!played) render(false); });
    }

    void startNextDownload() {
        if (!media || downloadState || benchmarkRequest.valid()) return;
        while (!downloadQueue.empty() && cached(downloadQueue.front())) downloadQueue.pop_front();
        if (downloadQueue.empty()) return;
        auto episode = std::move(downloadQueue.front());
        downloadQueue.pop_front();
        downloading = episode;
        activeCacheBytes = partialCacheBytes(episode);
        downloadState = std::make_shared<hub::Download>();
        cacheSleep = {};
        wakeLock.set(true);
        downloadSpeed = {};
        savedSpeed = {};
        showTransfer("正在准备缓存 · " + episode.title);
        cacheRequest = std::async(std::launch::async,
            [api = *media, episode, path = cachePath(episode), state = downloadState] {
                return api.cache(episode, path, *state);
            });
    }

    void removeCache(const Episode& episode) {
        if (downloadState && downloading.id == episode.id) {
            brls::Application::notify("请先暂停本集的缓存");
            return;
        }
        auto* dialog = new brls::Dialog("删除「" + episode.title + "」的本地缓存？");
        dialog->addButton("取消", [] {});
        dialog->addButton("删除", [this, episode] {
            // A queued episode may have started while the confirmation was visible.
            if (downloadState && downloading.id == episode.id) {
                brls::Application::notify("请先暂停本集的缓存");
                return;
            }
            const auto queued = queuedDownload(episode.id);
            if (queued != downloadQueue.end()) downloadQueue.erase(queued);
            std::error_code error;
            auto target = cachePath(episode);
            fs::remove(target, error);
            if (!error) fs::remove(hub::partialPath(target), error);
            for (int slot : {0, 1})
                if (!error) fs::remove(hub::PartialCache::index(hub::partialPath(target), slot), error);
            if (!error) fs::remove(hub::tailPath(target), error);
            if (error) brls::Application::notify("无法删除缓存");
            render(false);
        });
        dialog->open();
    }

    struct Directory {
        std::atomic<bool> done{false};
        bool failed=false, displayed=false;
        std::vector<std::string> folders;
        std::shared_ptr<hub::PicturePages> images=std::make_shared<hub::PicturePages>();
    };
    std::map<std::string,std::shared_ptr<Directory>> directories;
    std::map<std::string,size_t> folderPosition;
    bool reading=false;
    Directory* listing(const std::string& path) {
        if (!media) return nullptr;
        auto& current=directories[path];
        if (!current) {
            current=std::make_shared<Directory>();
            brls::async([result=current, source=*media, path] {
                try {
                    for (auto file : source.files(path)) {
                        if (file.directory) result->folders.push_back(file.name);
                        else if (file.size && hub::pictureName(file.name)) {
                            if (!path.empty()) file.name=path+"/"+file.name;
                            result->images->push_back(std::move(file));
                        }
                    }
                    std::sort(result->images->begin(),result->images->end(),[](auto& a,auto& b) {
                        return hub::pageBefore(a.name,b.name);
                    });
                } catch (...) { result->failed=true; }
                result->done=true;
            });
        }
        if (!current->done) return nullptr;
        current->displayed=true;
        return current.get();
    }
    bool backFolder() {
        if (section != Section::Library) return false;
        if (!folder.empty()) {
            autoFolder=false;
            folder=hub::parentFolder(folder);
            render(true);
        }
        return true;
    }
    ShelfEntry folderEntry(const std::string& name, const std::string& path) {
        ShelfEntry entry{name, "文件夹", "svg/bpx-svg-sprite-collection.svg"};
        entry.open = [this, path] {
            brls::sync([this, path] {
                if (auto* card=dynamic_cast<HubShelfCard*>(brls::Application::getCurrentFocus()))
                    folderPosition[folder]=card->getIndex();
                folder = path;
                autoFolder = false;
                nextProgressPull = {};
                render(true);
            });
        };
        return entry;
    }

    void render(bool focusRows) {
        if (reading) return;
        if (section == Section::Library && autoFolder) {
            auto candidate=hub::singleEpisodeFolder(episodes);
            auto* top=listing("");
            if (media && (!top || (!top->failed && (!top->images->empty() ||
                top->folders.size()!=1 || top->folders.front()!=candidate)))) candidate.clear();
            folder=candidate;
        }
        auto* current = page();
        current->registerAction("",brls::BUTTON_B,[this](brls::View*){return section!=Section::Library || backFolder();},
                                    true,false,brls::SOUND_NONE);
        current->heading->setText(folder);
        current->heading->setVisibility(folder.empty() ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
        current->transfer->setText(transferMessage);
        current->transfer->setVisibility(transferMessage.empty() ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
        updateAlbumView();
        if (section==Section::Album) return;
        if (section == Section::Connection) {
            current->showStatus(connectionMessage);
            const auto entries = connectionEntries();
            for (size_t i = 0; i < entries.size(); ++i) current->connectionCards[i]->bind(entries[i]);
            return;
        }

        auto* grid = current->grid;
        auto* selected = dynamic_cast<HubShelfCard*>(brls::Application::getCurrentFocus());
        const auto selectedIndex = !focusRows && selected ? selected->getIndex() : folderPosition[folder];
        std::vector<ShelfEntry> entries;
        {
            const std::string prefix = folder.empty() ? "" : folder + "/";
            std::set<std::string,decltype(&hub::pageBefore)> children(&hub::pageBefore);
            auto* listingNow=listing(folder);
            if (listingNow) children.insert(listingNow->folders.begin(),listingNow->folders.end());
            std::vector<Episode> visible;
            for (const auto& episode : episodes) {
                if (episode.relativePath.compare(0, prefix.size(), prefix)) continue;
                auto child = episode.relativePath.find('/', prefix.size());
                if (child == std::string::npos) visible.push_back(episode);
                else children.insert(episode.relativePath.substr(prefix.size(), child - prefix.size()));
            }
            const auto videoCount = folder.empty() ? episodes.size() : visible.size();
            const auto imageCount=listingNow ? listingNow->images->size() : 0;
            std::string status=std::to_string(videoCount)+" 个视频";
            if (imageCount) status+=" · "+std::to_string(imageCount)+" 张图片";
            if (!children.empty()) status+=" · "+std::to_string(children.size())+" 个文件夹";
            if (media && !listingNow) status+=" · 正在读取目录";
            else if (listingNow && listingNow->failed) status+=" · 图片目录读取失败，按 ZR 重试";
            else if (!videoCount && !imageCount && children.empty()) status="目录为空";
            current->showStatus(notice.empty() ? status : notice);
            for (const auto& name : children) entries.push_back(folderEntry(name, prefix + name));
            for (const auto& episode : visible) entries.push_back(episodeEntry(episode));
            for (size_t i=0;i<imageCount;++i) {
                auto pages=listingNow->images;
                const auto& file=pages->at(i);
                ShelfEntry entry{file.name.substr(prefix.size()),"图片 · "+std::to_string(i+1)+" / "+
                    std::to_string(imageCount),"hub/picture.svg"};
                entry.open=[this,pages,i] {
                    if (!media || reading) return;
                    reading=true;
                    brls::Application::pushActivity(new hub::ReaderActivity(new hub::Reader(*media,pages,i)),
                                                    brls::TransitionAnimation::NONE);
                };
                entries.push_back(std::move(entry));
            }
            if (entries.empty())
                entries.push_back({media && !listingNow ? "正在读取目录…" : "没有可浏览的内容",
                                   folder.empty() ? "ZR 刷新片库" : "B 返回上级目录","svg/bpx-svg-sprite-collection.svg"});
        }
        if (selected || brls::Application::getCurrentFocus()==current) {
            current->parking=true;
            brls::Application::giveFocus(current);
            current->parking=false;
        }
        grid->setDefaultCellFocus(selectedIndex);
        grid->setDataSource(new HubShelfGrid(std::move(entries)));
        if ((focusRows || selected || brls::Application::getCurrentFocus()==current) && grid->getDefaultFocus())
            brls::Application::giveFocus(grid->getDefaultFocus());
    }

    ShelfEntry episodeEntry(const Episode& episode) {
        const auto progress = history->get(episode.id);
        const bool active = downloadState && downloading.id == episode.id;
        const bool isCached = !active && cached(episode);
        const auto partial = active ? activeCacheBytes : isCached ? 0 : partialCacheBytes(episode);
        ShelfEntry entry{episode.title, watchLabel(progress), "svg/widget-video-play-count-grey.svg", progress.percent()};
        entry.episodeId = episode.id;
        const auto queued = queuedDownload(episode.id);
        if (isCached) entry.cacheStatus = "已缓存";
        else if (queued != downloadQueue.end())
            entry.cacheStatus = fmt::format("排队中 · 第 {} 个", queued - downloadQueue.begin() + 1);
        else if (active || partial) entry.cacheStatus = "已缓存 " + cachePercent(partial, episode.size);
        auto play = [this, episode](bool restart) { requestPlayback(episode, restart); };
        entry.open = [play] { play(false); };
        entry.openLabel = "播放";
        if (progress.position > 0 && !progress.finished) entry.restart = [play] { play(true); };
        if (!isCached && hub::remoteId(episode.id) && media) {
            entry.cache = [this, episode] { toggleCache(episode); };
            if (active) entry.cacheLabel = "暂停缓存";
            else if (queued != downloadQueue.end()) entry.cacheLabel = "取消排队";
            else entry.cacheLabel = partial ? "继续缓存" : "缓存原片";
        }
        if (isCached || partial) entry.remove = [this, episode] { removeCache(episode); };
        return entry;
    }

    void requestPlayback(const Episode& episode, bool restart) {
        if (benchmarkRequest.valid()) {
            brls::Application::notify("请先停止测速");
            return;
        }
        if (played) return;
        Episode selected = episode;
        std::optional<hub::Media> source;
        if (cached(episode)) selected.source = cachePath(episode).u8string();
        if (selected.source.empty()) source = media;
        auto activeDownload = downloading.id == episode.id ? downloadState : nullptr;
        if (selected.source.empty() && !source) {
#ifndef MPV_BUNDLE_DLL
            if (hub::remoteId(episode.id) && (activeDownload
                ? activeCacheBytes > activeDownload->tailBytes.load()
                : hub::cachedBodySize(cachePath(episode), episode.size) != 0)) {
                brls::Application::notify("离线播放 · 仅限已缓存片段");
            } else
#endif
            {
                brls::Application::notify("本机没有可播放的缓存，请连接片库");
                return;
            }
        }
        auto server = progressMedia && hub::remoteId(episode.id) ? progressMedia->serverUrl() : std::string{};
        played = true;
        const bool local = !selected.source.empty();
        auto* playback = new HubPlayback(std::move(selected), history, restart, std::move(source),
            cachePath(episode), activeDownload, std::move(server));
        playingId = episode.id;
        timeline = playback->timeline;
        if (local) {
            playback->timeline->complete = true;
            playback->timeline->update({}, 0);
        } else if (!activeDownload) {
            // Recover paused downloads off the UI thread. Never keep a player alive for SD reads.
            brls::async([weak = timeline, path = cachePath(episode), size = episode.size] {
                if (weak.expired()) return;
                auto ranges = hub::savedRanges(path, size);
                brls::sync([weak, ranges = std::move(ranges)] {
                    if (auto current = weak.lock(); current && !current->complete && current->disk.empty())
                        current->disk = ranges;
                });
            });
        }
        brls::Application::pushActivity(playback, brls::TransitionAnimation::NONE);
    }

    fs::path root;
    std::atomic<bool> stopScreenshots{false};
    std::future<std::string> screenshots;
    std::chrono::steady_clock::time_point nextScreenshots{};
    std::mutex albumMutex;
    bool albumDirty=false;
    hub::AlbumProgress albumDisplay,albumPending;
    DownloadSpeed albumSpeed;
    std::string albumRate, screenshotStatus="相册同步 · 准备检查";
    hub::BluetoothAudio bluetooth{root / "bluetooth-device.txt"};
    std::shared_ptr<History> history;
    std::vector<Episode> episodes;
    std::optional<hub::Media> media;
    std::optional<hub::Media> progressMedia;
    std::future<ProgressSync> syncRequest;
    std::chrono::steady_clock::time_point nextProgressAttempt{}, nextProgressPull{};
    std::string notice;
    std::future<Catalog> catalogRequest;
    std::uint32_t lastNetwork = 0;
    std::chrono::steady_clock::time_point nextNetworkCheck{};
    std::future<bool> cacheRequest;
    CacheWakeLock wakeLock;
    hub::CacheSleepPolicy cacheSleep;
    bool autoFolder = true;
    std::atomic<bool> benchmarkCancelled{false};
    std::uint32_t benchmarkNetwork = 0;
    std::chrono::steady_clock::time_point nextBenchmarkCheck{};
    std::future<std::vector<std::string>> benchmarkRequest;
    std::vector<std::string> benchmarkResults;
    std::deque<Episode> downloadQueue;
    std::string playingId;
    std::weak_ptr<hub::CacheTimeline> timeline;
    std::future<std::vector<Episode>> connectionRequest;
    std::optional<hub::MediaSettings> connectionDraft;
    std::optional<hub::Media> testedMedia;
    std::string connectionMessage;
    std::shared_ptr<hub::Download> downloadState;
    Episode downloading{};
    std::uintmax_t activeCacheBytes = 0;
    DownloadSpeed downloadSpeed, savedSpeed;
    ShelfUpdates updates;
    std::string folder;
    std::string transferMessage;
    Section section = Section::Library;
    bool played = false;
    AutoTabFrame* tabs = nullptr;
};
}

void Intent::openHub() {
    brls::Application::pushActivity(new HubShelf(), brls::TransitionAnimation::NONE);
}
