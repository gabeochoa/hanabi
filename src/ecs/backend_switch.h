#pragma once

// Switching backends without a relaunch.
//
// The hard part is not making the new client. It's proving nothing from
// the old one can land afterwards: a catalog walk still in flight, a held
// session socket, a warmer writing transcripts, a transcript cache keyed
// by ids another backend also uses, tabs and a closed-tab stack naming
// threads that don't exist here. So a switch stops every socket, retires
// every future whole (their answers have nowhere to land), moves the disk
// cache to the new endpoint's namespace, and prunes the old backend's
// conversations out of the layout. Settings and the reader's configured
// pages aren't that backend's data, so they keep their places.
//
// Futures retire into a detached holder rather than being destroyed here,
// because a std::async future's destructor blocks until its network call
// ends. The call may still finish against the old backend -- a send the
// reader already made should -- but this app will never read its answer.

#include <memory>
#include <string>
#include <thread>
#include <utility>

#include "../api/chat_providers.h"
#include "../api/disk_cache.h"
#include "../api/issue_runner.h"
#include "pane_state.h"
#include "tab_model.h"

namespace ecs::backend_switch {

template <typename T>
inline void retire(T&& held) {
    std::thread([held = std::move(held)]() mutable { (void)held; }).detach();
}

template <typename T>
inline void reset(T& value) {
    T old = std::move(value);
    value = T{};
    retire(std::move(old));
}

inline void stop(std::unique_ptr<api::EventSubscription> sub) {
    if (!sub) return;
    std::thread([sub = std::move(sub)]() mutable {
        sub->stop();
        sub.reset();
    }).detach();
}

// Everything the old backend taught this process, gone in one place. A
// field added to AppComponent that holds backend data belongs here too;
// the alternative is a switch that looks clean until two backends happen
// to share a session id.
inline void clear_backend_state(AppComponent& app) {
    if (app.transfer) app.transfer->cancel.store(true);
    stop(std::move(app.catalogFeedSub));
    app.catalogFeedClient = nullptr;
    for (auto& [id, sub] : app.liveSubs) {
        (void)id;
        stop(std::move(sub.sub));
    }
    reset(app.liveSubs);
    app.catalogFeed = std::make_shared<model::CatalogFeedState>();
    {
        std::lock_guard<std::mutex> lock(app.warmState->mu);
        ++app.warmState->pump_generation;
        app.warmState->alerts.clear();
        app.warmState->recents.clear();
    }
    app.warmState = std::make_shared<model::WarmState>();
    app.openThreadLive = false;
    app.lastCatalogReadBegan = 0;
    app.lastEventRefresh = 0;
    app.searchIndexingLine.clear();

    reset(app.listFuture);
    app.listPending = false;
    app.replace_sessions({});
    app.listState = LoadState::Idle;
    app.listError.clear();
    app.listFailureNoticed = false;
    app.liveListSeen = false;
    reset(app.subagentListFuture);
    app.subagentListPending = false;
    app.subagentListState = LoadState::Idle;
    app.subagentListError.clear();
    app.replace_subagent_sessions({});
    app.requestSubagentRefresh = false;
    reset(app.createdAtFuture);
    app.createdAtPending = false;
    app.createdAt.clear();
    app.createdAtRefused.clear();
    app.createdAtLoaded = false;
    ++app.createdAtRevision;
    app.clear_transcript_cache();
    reset(app.searchIndex);
    app.searchPanels.clear();
    app.searchCursorId.clear();
    app.searchDrawnIds.clear();
    app.listCursorId.clear();
    app.expandedParents.clear();
    ++app.expandedRevision;
    app.automationCount = 0;
    model::pane_states().clear();
    app.findStates = {};

    app.requestOpenTab.clear();
    app.requestNewChatProvider.clear();
    app.requestDeleteChat.clear();
    app.requestSplitOpen.clear();
    app.requestSplitClose = false;
    app.requestSplitToggle = false;
    app.requestTile = model::TileRequest::None;
    reset(app.shortcodeFuture);
    app.shortcodeCode.clear();
    app.shortcodeUrl.clear();
    app.shortcodeResolved.clear();
    app.restoreTabIds.clear();
    app.restorePinnedIds.clear();
    app.restoreActiveId.clear();
    app.restoreTabLayout.clear();
    app.restoreDone = true;

    app.requestToggleStar.clear();
    app.requestSetStarId.clear();
    app.requestToggleArchive.clear();
    reset(app.bulk);
    app.bulkVisibleOrder.clear();
    app.bulkVisibleOrderShown.clear();
    app.requestSetArchiveId.clear();
    app.requestToggleMute.clear();
    app.on_client_replaced();
    // The inbox driver keeps in-flight reads under their generation and
    // drops their answers itself; only its request is ours to clear.
    app.snoozeCustomPending.reset();
    app.rowDrag = {};
    app.expandedPiles.clear();
    app.expandedStretches.clear();
    app.collapsedPiles.clear();
    app.expandedMsgs.clear();
    app.thinkingRows.clear();
    app.deliveryRows.clear();
    app.rawMsgs.clear();
    app.expandedNotices.clear();
    app.expandedCompaction.clear();
    app.expandedTables.clear();
    app.menuTableRows.clear();

    reset(app.memory);
    app.memoryNewKeyDraft.clear();
    app.sensitiveGate = AppComponent::Gate::Unknown;
    app.sensitiveGateAsked = false;
    reset(app.sensitiveGateFuture);
    app.newThreadSensitiveAsk = false;
    app.newThreadBornSensitive = false;
    app.newThreadName.clear();
    app.chatSelection.clear();
    reset(app.overlayWrites);
    app.archiveWaiting.clear();
    app.overlayWriteQueue.clear();
    app.archivePrior.clear();
    reset(app.pinSync);
    app.webFolders = {};
    app.webFoldersAt = -1.0;
    reset(app.webFoldersFuture);
    app.folderUndo.reset();
    app.webFolderQueue.clear();
    reset(app.webFolderOps);
    reset(app.linkPreviews);
    app.requestRefileId.clear();
    app.requestRefileSpace.clear();
    reset(app.refiles);
    app.sessionSpace.clear();
    reset(app.spaceIndexFuture);
    app.spaceIndexAt = -1.0;
    reset(app.spaceSettings);
    reset(app.peoplePhotos);
    app.spaces.clear();
    ++app.spacesRevision;
    app.spacesRequested = false;
    app.spacesLoaded = false;
    app.spacesError.clear();
    app.boards = {};
    app.artifactsPane = {};
    reset(app.spacesFuture);
    app.paletteOpen = false;
    app.paletteQuery.clear();
    app.paletteCursorId.clear();
    app.viewerImagePath.clear();
    app.viewerImageName.clear();
    app.viewerPreviewKind.clear();
    app.artifactFetchPending = false;

    app.requestKickoff.reset();
    app.requestSend.reset();
    app.requestStream.reset();
    app.composerSubmit.reset();
    app.composerRestore = {};
    app.askRescued = {};
    app.requestRetrySessionId.clear();
    app.requestRetryMessage.reset();
    app.sendingMessage = {};
    app.slashMenuOpen = false;
    app.mentionMenuOpen = false;
    app.modelPopoverOpen = false;
    app.planPopoverOpen = false;
    app.changesPopoverOpen = false;
    app.contextPopoverOpen = false;
    app.foldPopoverOpen = false;
    app.nodePopoverOpen = false;
    reset(app.serverDrafts);
    app.pendingNodeId.clear();
    app.nodeRoster.clear();
    app.nodeRosterLoaded = false;
    app.nodeRosterError.clear();
    ++app.nodeRosterRevision;
    app.nodeRosterReadAt = 0;
    reset(app.nodeRosterFuture);
    reset(app.nodeAttachFuture);
    app.nodeAttachSession.clear();
    app.nodeAttachError.clear();
    app.attachAsks.clear();
    app.askState = {};
    app.askFocused = false;
    app.askOnScreen = false;
    reset(app.askRefreshes);
    app.requestAskSessionId.clear();
    reset(app.askFuture);
    app.askInFlightSession.clear();

    reset(app.kickoffFuture);
    app.kickoffPending = false;
    app.kickoffMessage = {};
    reset(app.steerFuture);
    app.steerPending = false;
    app.steerSessionId.clear();
    reset(app.sendFuture);
    app.sendPending = false;
    app.sendSessionId.clear();
    app.optimisticSendId.clear();
    // The old endpoint's outbox stays on its disk namespace. This one
    // enumerates its own, so a held prompt can't be replayed elsewhere.
    app.outboxRetry = {};
    app.outboxRestored = false;
    app.outboxSuppressAdd = false;
    app.outboxRetryId.clear();
    app.outboxRetryMessage = {};
    app.pendingSendQueue.clear();
    app.queueRefreshCovers.clear();
    app.queuedEditing = {};
    app.streamActive = false;
    app.streamSessionId.clear();
    app.streamPhase = AppComponent::StreamPhase::Idle;
    app.streamBuffer.clear();
    app.streamQueue.reset();
    app.streamCollected.reset();
    app.streamTextDrained = 0;
    app.streamHasText = false;
    app.streamAccepted = false;
    app.streamActivity.clear();
    app.streamLiveId.clear();
    app.streamUserId.clear();
    app.streamBaseTailId.clear();
    app.streamSettles.clear();
    app.transfer.reset();
    reset(app.streamCollectFuture);
    app.streamCollecting = false;
    app.streamPendingMessage = {};
    app.streamPendingSession.clear();
    app.authFlow.reset();
    app.showAuth = false;
    app.authNeedsBegin = false;
    reset(app.authBeginFuture);
    app.authBeginPending = false;
    app.requestReadWrite.clear();
    app.readMirrored.clear();
    reset(app.readWriteFuture);

    app.rowMenuOpen = false;
    app.messageMenuOpen = false;
    app.dismiss_toast();
    app.renameOpen = false;
    app.renameSessionId.clear();
    app.requestInterruptId.clear();
    app.interruptInFlightId.clear();
    reset(app.interruptFuture);
    app.interruptPending = false;
    app.haltSerializers.clear();
    app.haltWrites.clear();
    app.haltInFlight.reset();
    reset(app.haltFuture);
    app.haltAwaitingObservation.clear();
    app.haltMarkUnconfirmed.clear();
    app.haltRetryable.clear();
    app.interruptSettlingId.clear();
    app.deliverWhenQueued.clear();
    app.requestRenameId.clear();
    app.renamePending = false;
    app.renameInFlightId.clear();
    reset(app.renameFuture);
    app.requestSessionOptions.reset();
    app.tuningInFlight.reset();
    reset(app.tuningFuture);
    app.clear_tuning_outcome();
    app.requestCompaction.reset();
    app.compactionInFlight.reset();
    reset(app.compactionFuture);
    app.compactionBySession.clear();
    app.requestForkSourceId.clear();
    app.requestForkMessage.reset();
    app.forkPending = false;
    reset(app.forkFuture);
    app.requestIssueText.clear();
    app.issuePending = false;
    reset(app.issueFuture);
    reset(app.companion);
    app.markupOpen = false;
    app.generatedTitleWait = {};
    app.attachPausedIds.clear();
    app.knownControlModes.clear();
    app.attachRefusals.clear();
    app.transcriptFetchFailures.clear();
    app.settings = {};
    app.settingsState = LoadState::Idle;
    app.settingsError.clear();
    app.requestSettings = false;
    reset(app.settingsFuture);
    app.settingsPending = false;
    // The model menu binds itself to the new client on its next frame and
    // orphans the old ask there; that rule already has tests.
}

inline std::string endpoint_name(const AppComponent& app, const std::string& id) {
    if (id == api::kMockEndpointId) return "Mock";
    if (const api::BackendEndpoint* e = app.backendSettings.find(id))
        return e->name;
    return id;
}

// Consume one requested switch. True when the client changed.
inline bool drive(TabStripComponent& strip, AppComponent& app) {
    if (!app.requestBackendSwitch) return false;
    const std::string id = *app.requestBackendSwitch;
    app.requestBackendSwitch.reset();
    const api::BackendEndpoint* endpoint = app.backendSettings.find(id);
    if (id != api::kMockEndpointId && endpoint == nullptr) return false;
    if (id == app.backendEndpointId && app.backendError.empty()) return false;

    // Where the reader is standing, with the document holding this
    // frame's selections and pins before anything prunes it.
    if (!app.layoutDocumentPending) model::sync_layout_from_ui(strip, app);
    const bool inSettings = app.showSettings ||
        model::is_settings_tab(app.pane().selectedId);
    const std::string settingsId =
        model::surface_tab_id(model::Surface::Settings);

    clear_backend_state(app);

    // Namespace before client: the epoch moves with it, and every late
    // reader or writer that captured the old epoch now refuses to write.
    api::disk_cache::set_namespace(
        endpoint != nullptr ? endpoint->cache_key() : "endpoint:mock",
        /*migrate_flat=*/false);
    // The providers wrap the new client too. Their chats belong to no
    // backend, so a switch shouldn't cost the reader a single one.
    app.client = api::with_chat_providers(
        endpoint != nullptr
            ? api::make_endpoint_client(*endpoint, app.backendBaseConfig)
            : api::make_client(api::Config{}),
        app.backendSettings);
    app.backendEndpointId = id;
    app.backendError.clear();
    app.backend_label = app.client ? app.client->backend_label() : "none";
    // An endpoint's own base, empty included; Mock falls back to the
    // configured one because it has no endpoint record of its own.
    app.webBaseUrl = endpoint != nullptr ? endpoint->web_base_url
                                         : app.backendBaseConfig.web_base_url;
    Settings::get().set_backend_endpoint(id);
    // The namespace just moved under every cache, and the settings file
    // is the record of where the reader now stands. A pending burst
    // shouldn't leave the old endpoint on disk for a crash to restore,
    // and a switch is heavy enough that the write isn't what it costs.
    Settings::get().write_save_file();
#ifndef AFTER_HOURS_ENABLE_E2E_TESTING
    api::issues::runner_override() =
        app.backend_label == "mock" ? api::issues::MockRunner::run
                                    : api::issues::RunFn{};
#endif

    // The layout, pruned rather than rebuilt. A group, a Multiplex cell
    // or the closed-tab stack can all name an old thread without a tab
    // entity anywhere near it, which is why the prune walks the document
    // instead of the strip -- and a page or a provider chat beside that
    // thread keeps its
    // split, its cell and its place, because switching to Mock closing
    // somebody's tabs would arrive as a bug report. Empty cells ride along
    // as a surviving group's shape, and unknown nodes go, since nothing
    // here can say whose data one holds.
    for (Pane& pane : app.panes) reset(pane);
    while (app.panes.size() > 2) app.panes.pop_back();
    while (app.panes.size() < 2) app.panes.emplace_back();
    if (!model::layout_prune_panels(app.layoutDocument, [](std::string_view item) {
            return model::is_web_panel_tab(item) || model::is_settings_tab(item) ||
                   model::is_empty_cell(item) ||
                   api::chat_provider::is_id(item);
        })) {
        // A refused prune leaves the old document whole, threads included,
        // and that's the one outcome a switch may not have.
        const auto sidebar = app.layoutDocument.sidebar;
        app.layoutDocument = model::empty_layout_document();
        app.layoutDocument.sidebar = sidebar;
    }
    app.layoutDocument.extra["backend_endpoint"] = id;
    app.layoutDocumentPending = false;
    // The switch emptied this, not the reader closing tabs, so the save
    // may not put an empty document over the layout the old endpoint left
    // on disk.
    app.layoutEmptyIsReaders = false;
    app.focusedPane = 0;
    strip.close_menu();
    strip.clear_drag();
    model::materialize_layout(strip, app, false, false);
    if (inSettings) model::open_session_in_tab(strip, app, settingsId);
    app.view = inSettings || !model::browser_tab_ids(app.layoutDocument).empty() ||
                       !app.pane().selectedId.empty()
                   ? SmartView::Chat
                   : SmartView::Home;
    app.requestListRefresh = true;
    app.raise_toast("Backend: " + endpoint_name(app, id), std::string(),
                    AppComponent::ToastUndo::None);
    return true;
}

}  // namespace ecs::backend_switch
