// Copyright 2026 The Arcium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "arcium/ui/browser/browser_sidebar_controller.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "arcium/browser/arcium_profile_state.h"
#include "arcium/common/arcium_features.h"
#include "arcium/ui/browser/command_box.h"
#include "arcium/ui/browser/peek_controller.h"
#include "arcium/ui/browser/session_rebuild_nudge.h"
#include "arcium/ui/browser/space_switcher.h"
#include "arcium/ui/browser/split_band.h"
#include "arcium/ui/browser/split_controller.h"
#include "arcium/ui/browser/tab_search_service.h"
#include "arcium/ui/browser/welcome_controller.h"
#include "arcium/ui/sidebar/extensions_row_view.h"
#include "arcium/ui/sidebar/nav_row_view.h"
#include "arcium/ui/sidebar/sidebar_metrics.h"
#include "arcium/ui/sidebar/sidebar_view.h"
#include "arcium/ui/sidebar/url_pill_view.h"
#include "arcium/ui/sidebar/view_snapshot.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/location.h"
#include "base/memory/ptr_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/autocomplete/autocomplete_classifier_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ssl/chrome_security_state_util.h"
#include "chrome/browser/ui/browser.h"
#include "chrome/browser/ui/browser_commands.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/bubble_anchor_util.h"
#include "chrome/browser/ui/page_info/page_info_dialog.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/extensions/extensions_toolbar_button.h"
#include "chrome/browser/ui/views/extensions/extensions_toolbar_desktop.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/contents_container_view.h"
#include "chrome/browser/ui/views/frame/layout/browser_view_layout_params.h"
#include "chrome/browser/ui/views/frame/multi_contents_view.h"
#include "chrome/browser/ui/views/location_bar/location_bar_view.h"
#include "chrome/browser/ui/views/toolbar/toolbar_view.h"
#include "components/omnibox/browser/autocomplete_classifier.h"
#include "components/omnibox/browser/autocomplete_match.h"
#include "content/public/browser/page_navigator.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/referrer.h"
#include "third_party/metrics_proto/omnibox_event.pb.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "ui/compositor/layer.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace arcium {

namespace {

// The toolbar's extensions strip. Chromium 158 keeps it behind an accessor
// named for tests, the only one that returns the view itself; it is null when
// the strip is drawn by the WebUI toolbar, which Kyuzen does not turn on.
ExtensionsToolbarDesktop* ExtensionsStrip(ToolbarView* toolbar) {
  return toolbar ? toolbar->extensions_container_for_testing() : nullptr;
}

}  // namespace

// static
std::unique_ptr<BrowserSidebarController> BrowserSidebarController::MaybeCreate(
    BrowserView* browser_view) {
  if (!features::IsSidebarEnabled() ||
      browser_view->browser()->GetType() !=
          BrowserWindowInterface::TYPE_NORMAL) {
    return nullptr;
  }
  return base::WrapUnique(new BrowserSidebarController(browser_view));
}

BrowserSidebarController::BrowserSidebarController(BrowserView* browser_view)
    : browser_view_(browser_view) {
  // One model, binding and store per profile, not per window: a second
  // window on the same profile must see the same entries. GetForBrowserContext
  // also starts the (asynchronous) load the first time it is asked.
  ArciumProfileState* state =
      ArciumProfileState::GetForBrowserContext(browser_view->GetProfile());
  // Every warm/cold transition has to reach the session file, and the only
  // thing that writes it is a command rebuild. Installed here because this is
  // where the profile and the binding first meet on the //chrome side; it is
  // per profile and idempotent, so a second window re-installs the same thing.
  InstallSessionRebuildNudge(browser_view->GetProfile(), state->binding());
  // Before the model and the service, both of which hold a bare pointer to
  // it, and before the sidebar view, which draws whatever space it names.
  space_switcher_ = std::make_unique<SpaceSwitcher>(
      browser_view_->browser()->tab_strip_model(), state->model(),
      state->binding());
  space_switcher_->SetBlankTabCallback(
      base::BindRepeating(&BrowserSidebarController::ShowCommandBoxWithNoText,
                          weak_factory_.GetWeakPtr()));
  model_ = std::make_unique<SidebarTabModel>(
      browser_view->browser()->tab_strip_model(), state->model(),
      state->binding(), space_switcher_.get());
  // One archive per profile (it is one SQLite file), one service per window
  // (a tab is in exactly one strip). Off the record there is neither: see
  // ArciumProfileState::archive().
  if (state->archive()) {
    archive_service_ = std::make_unique<ArchiveService>(
        browser_view->browser()->tab_strip_model(), state->model(),
        state->binding(), state->archive(), state->archive_runner(),
        &archive_clock_, space_switcher_.get());
    model_->SetArchiveService(archive_service_.get());
  }
  tab_search_ = std::make_unique<TabSearchService>(
      browser_view->browser()->tab_strip_model(), state->model(),
      state->binding(), archive_service_.get(), space_switcher_.get());
  SidebarView::Delegate delegate;
  delegate.toggle_sidebar = base::BindRepeating(
      &BrowserSidebarController::ToggleVisibility, base::Unretained(this));
  delegate.back = base::BindRepeating(&BrowserSidebarController::ExecuteCommand,
                                      base::Unretained(this), IDC_BACK);
  delegate.forward =
      base::BindRepeating(&BrowserSidebarController::ExecuteCommand,
                          base::Unretained(this), IDC_FORWARD);
  delegate.reload =
      base::BindRepeating(&BrowserSidebarController::ExecuteCommand,
                          base::Unretained(this), IDC_RELOAD);
  delegate.edit_url =
      base::BindRepeating(&BrowserSidebarController::ExecuteCommand,
                          base::Unretained(this), IDC_FOCUS_LOCATION);
  delegate.open_extensions =
      base::BindRepeating(&BrowserSidebarController::OpenExtensionsMenu,
                          weak_factory_.GetWeakPtr());
  delegate.copy_link = base::BindRepeating(
      &BrowserSidebarController::CopyCurrentUrl, weak_factory_.GetWeakPtr());
  delegate.open_site_info = base::BindRepeating(
      &BrowserSidebarController::ShowSiteInfo, weak_factory_.GetWeakPtr());
  view_ = browser_view_->AddChildView(
      std::make_unique<SidebarView>(model_.get(), std::move(delegate)));
  model_->AddObserver(this);
  // Nothing is built for a peek until one opens: this object holds a pointer
  // to the window and an entry in the strip's observer list, and allocates
  // the view and the page only when a link asks for one.
  if (features::IsPeekEnabled()) {
    peek_ = std::make_unique<PeekController>(browser_view_);
  }
  // Two pointers and no allocation until something is split: the window's
  // split view exists to answer questions, and Chromium owns the panes.
  split_ = std::make_unique<SplitController>(
      browser_view_->browser()->tab_strip_model(), space_switcher_.get(),
      model_.get(), state->model());
  model_->SetSplitController(split_.get());
  if (space_switcher_) {
    space_switcher_->SetSplitController(split_.get());
  }
  // The sidebar's rows announce their own drags; the band for dropping one
  // beside the page is built when that starts and freed when it ends.
  split_band_ = std::make_unique<SplitBand>(
      browser_view_, view_->drag_session(),
      base::BindRepeating(&SidebarTabModel::CanPutBesideActive,
                          base::Unretained(model_.get())),
      base::BindRepeating(&BrowserSidebarController::OnSplitDrop,
                          weak_factory_.GetWeakPtr()));
  UpdateNavButtons();
  MaybeScheduleSnapshot();
  MaybeShowCommandBoxForDebugging();
  MaybeShowWelcome();
}

BrowserSidebarController::~BrowserSidebarController() {
  // First: the peek's view is a child of the BrowserView and its page is a
  // tab in the strip, and both are still whole here. ~BrowserView frees this
  // controller before it removes its own children.
  peek_.reset();
  welcome_.reset();
  // Before the BrowserView removes its own children, as the peek is: the
  // band's drop target is one of them, and the drag session it watches
  // belongs to another.
  split_band_.reset();
  // Both outlive `split_` by declaration order and point at it.
  model_->SetSplitController(nullptr);
  if (space_switcher_) {
    space_switcher_->SetSplitController(nullptr);
  }
  split_.reset();
  model_->RemoveObserver(this);
  // `model_` outlives `archive_service_` by declaration order, and holds a
  // pointer to it. Break that before the service is freed.
  model_->SetArchiveService(nullptr);
  archive_service_.reset();
}

int BrowserSidebarController::width() const {
  return visible_ ? metrics::kSidebarWidth : 0;
}

int BrowserSidebarController::TitlebarHeight() const {
  return metrics::kTitlebarHeight;
}

void BrowserSidebarController::AdjustLayoutParams(BrowserLayoutParams& params) {
  // Remember the frame's caption-button area so the nav row leaves room for
  // the traffic lights, then take the sidebar column off the leading edge and
  // give the page every pixel that is left.
  // GetBrowserLayoutParams is called several times per layout pass, so only
  // touch the view when the value changes; SetCaptionButtonWidth invalidates
  // layout and would otherwise loop.
  const int caption =
      static_cast<int>(params.leading_exclusion.ContentWithPadding().width());
  if (caption != caption_button_width_) {
    caption_button_width_ = caption;
    view_->SetCaptionButtonWidth(caption_button_width_);
  }
  params.InsetHorizontal(width(), /*leading=*/true);
  params.leading_exclusion = BrowserLayoutExclusionArea();
  // While a row is being dragged the page also gives up a strip at its
  // trailing edge, where the band for splitting the screen goes.
  if (split_band_) {
    params.InsetHorizontal(split_band_->ReservedWidth(), /*leading=*/false);
  }
}

void BrowserSidebarController::LayoutSidebar(const gfx::Rect& host_bounds) {
  view_->SetVisible(visible_);
  view_->SetBoundsRect(gfx::Rect(host_bounds.x(), host_bounds.y(), width(),
                                 host_bounds.height()));
  UpdateContentCorners();
  if (peek_) {
    peek_->Layout(PageArea());
  }
  if (split_band_) {
    split_band_->Layout(WholePageArea());
  }
  if (welcome_) {
    welcome_->Layout(WholePageArea());
  }
}

void BrowserSidebarController::OnSplitDrop(RowDragData payload, bool right) {
  if (!split_) {
    return;
  }
  if (payload.is_entry()) {
    split_->SplitWithActive(payload.entry_id, right);
  } else {
    split_->SplitWithActive(payload.tab_index, right);
  }
}

gfx::Rect BrowserSidebarController::WholePageArea() const {
  // Both panes and the divider, not just the pane in front: PageArea() is the
  // active contents container, which in a split is one half of the page, and
  // a target over one half would refuse the other.
  views::View* const contents = browser_view_->multi_contents_view();
  if (!contents) {
    return PageArea();
  }
  gfx::Point origin;
  views::View::ConvertPointToTarget(contents, browser_view_, &origin);
  return gfx::Rect(origin, contents->size());
}

gfx::Rect BrowserSidebarController::PageArea() const {
  // The page's own container, in the BrowserView's coordinates: a peek is a
  // child of the BrowserView, and the area it covers is exactly the area the
  // page occupies beside the sidebar.
  ContentsContainerView* container =
      browser_view_->GetActiveContentsContainerView();
  if (!container) {
    return gfx::Rect();
  }
  gfx::Point origin;
  views::View::ConvertPointToTarget(container, browser_view_, &origin);
  return gfx::Rect(origin, container->size());
}

void BrowserSidebarController::UpdateContentCorners() {
  // The radius goes to the page area as a whole rather than to the page's
  // container, because Chromium owns the container's corners: whenever a tab
  // is attached, a split starts or ends or the active pane changes, it sets
  // the active container's corners back to this value. Set on the container
  // directly, the corners lasted one frame. In a split Chromium uses its own
  // split radii and ignores this one. Cheap to call on every layout: it
  // returns early when the value has not changed.
  MultiContentsView* contents = browser_view_->multi_contents_view();
  if (!contents) {
    return;
  }
  const float r = visible_ ? metrics::kContentCornerRadius : 0.f;
  contents->SetBackgroundRadii(gfx::RoundedCornersF(r));
}

bool BrowserSidebarController::IsPositionInWindowCaption(
    const gfx::Point& point_in_browser_view) const {
  if (IsWindowTopGrabBand(point_in_browser_view)) {
    return true;
  }
  if (!visible_ || !view_->bounds().Contains(point_in_browser_view)) {
    return false;
  }
  gfx::Point p = point_in_browser_view;
  views::View::ConvertPointToTarget(browser_view_, view_, &p);
  return view_->IsPositionInWindowCaption(p);
}

bool BrowserSidebarController::IsWindowTopGrabBand(
    const gfx::Point& point_in_browser_view) const {
  // Everything runs to the window's edges -- the page beside the sidebar and
  // the sidebar's own first row -- so without this there is nothing along the
  // top to take hold of. The band draws nothing and moves nothing; it only
  // sends a press to the window rather than to whatever is underneath. It
  // spans the whole width, because the sidebar's top edge is as bare as the
  // page's.
  if (browser_view_->IsFullscreen()) {
    // Nothing to move and nowhere to move it, so every pixel stays with what
    // is drawn there.
    return false;
  }
  return point_in_browser_view.y() >= 0 &&
         point_in_browser_view.y() < metrics::kWindowTopGrabHeight;
}

void BrowserSidebarController::ToggleVisibility() {
  visible_ = !visible_;
  browser_view_->InvalidateLayout();
}

void BrowserSidebarController::HostLocationBar() {
  LocationBarView* bar = browser_view_->GetLocationBarView();
  if (!bar || !bar->parent() || view_->url_pill()->has_hosted_view()) {
    return;
  }
  // The toolbar keeps its pointer and delegate role; only the view moves.
  std::unique_ptr<views::View> owned = bar->parent()->RemoveChildViewT(bar);
  view_->url_pill()->SetHostedView(std::move(owned));
}

void BrowserSidebarController::HostExtensionsContainer() {
  ExtensionsToolbarDesktop* container =
      ExtensionsStrip(browser_view_->toolbar());
  if (!container || view_->extensions_row()->has_hosted_view()) {
    return;
  }
  // The toolbar keeps its pointer and its accessor, which is how extension
  // popups still find their owner; only the view moves. The same trade the
  // location bar makes one row up.
  if (!container->parent()) {
    return;
  }
  std::unique_ptr<views::View> owned =
      container->parent()->RemoveChildViewT(container);
  view_->extensions_row()->SetHostedView(std::move(owned));

  // The strip outlines itself while the pointer is over it, on a layer of its
  // own beside the strip's. In a toolbar the outline hugs a few icons; the
  // row makes the strip as wide as the sidebar, so here it was a large,
  // mostly empty box with the buttons in its corner. That outline is the one
  // layer Chromium puts beside the strip, and each button still lights up
  // under the pointer by itself.
  for (ui::Layer* layer :
       container->GetLayersInOrder(views::ViewLayer::kExclude)) {
    container->RemoveLayerFromRegions(layer);
  }

  // The strip carries its own button for opening the extensions menu, and the
  // pill has one already. Auto-hide mode was expected to take care of that
  // and does not: it only lets the button drop out when the strip is
  // squeezed, and in a row of its own it never is. So the row is told to skip
  // it. Hiding it instead is what does not work -- the strip's layout owns
  // which of its buttons show, and answering it takes the pinned extensions
  // down with the one button that was meant to go.
  view_->extensions_row()->SetSkippedButton(container->GetExtensionsButton());
}

void BrowserSidebarController::OnSidebarModelChanged() {
  UpdateNavButtons();
  UpdatePillForActiveTab();
}

void BrowserSidebarController::DidChangeVisibleSecurityState() {
  UpdatePillSecurity();
}

void BrowserSidebarController::PrimaryPageChanged(content::Page& page) {
  UpdatePillForActiveTab();
}

void BrowserSidebarController::UpdatePillForActiveTab() {
  content::WebContents* contents =
      browser_view_->browser()->tab_strip_model()->GetActiveWebContents();
  // Watch whichever tab is on screen, so a page that turns insecure while it
  // sits there is not read once at navigation and then trusted forever.
  if (contents != web_contents()) {
    Observe(contents);
  }
  view_->url_pill()->SetUrl(contents ? contents->GetLastCommittedURL()
                                     : GURL());
  UpdatePillSecurity();
}

void BrowserSidebarController::UpdatePillSecurity() {
  content::WebContents* contents = web_contents();
  const security_state::SecurityLevel level =
      contents ? chrome_security_state::GetSecurityLevel(contents)
               : security_state::NONE;
  // NONE is an internal page or a data URL: neither secure nor an accusation.
  // Only the two levels that exist to be warned about count as insecure.
  const bool insecure =
      level == security_state::WARNING || level == security_state::DANGEROUS;
  view_->url_pill()->SetConnectionSecure(!insecure);
}

void BrowserSidebarController::OpenExtensionsMenu() {
  ExtensionsToolbarDesktop* container =
      ExtensionsStrip(browser_view_->toolbar());
  if (!container) {
    return;
  }
  container->GetExtensionsButton()->ToggleExtensionsMenu();
}

void BrowserSidebarController::CopyCurrentUrl() {
  content::WebContents* contents =
      browser_view_->browser()->tab_strip_model()->GetActiveWebContents();
  if (!contents) {
    return;
  }
  // The pill shows a domain and this gives the whole address, which is the
  // point of having both.
  ui::ScopedClipboardWriter(ui::ClipboardBuffer::kCopyPaste)
      .WriteText(base::UTF8ToUTF16(contents->GetLastCommittedURL().spec()));
}

void BrowserSidebarController::ShowSiteInfo() {
  content::WebContents* contents =
      browser_view_->browser()->tab_strip_model()->GetActiveWebContents();
  if (!contents) {
    return;
  }
  // Chrome's own page information, not a panel of ours: it is a security
  // surface Chromium already writes, maintains and translates.
  ShowPageInfoDialog(contents, base::DoNothing(),
                     bubble_anchor_util::Anchor::kLocationBar);
}

void BrowserSidebarController::UpdateNavButtons() {
  // No active tab while the window is being built; chrome::CanGoForward does
  // not check for that.
  content::WebContents* contents =
      browser_view_->browser()->tab_strip_model()->GetActiveWebContents();
  view_->nav_row()->SetBackEnabled(contents && chrome::CanGoBack(contents));
  view_->nav_row()->SetForwardEnabled(contents &&
                                      chrome::CanGoForward(contents));
}

void BrowserSidebarController::MaybeScheduleSnapshot() {
  const base::CommandLine* command_line =
      base::CommandLine::ForCurrentProcess();
  if (!command_line->HasSwitch(features::kSnapshotSwitch)) {
    return;
  }
  int delay_seconds = 4;
  base::StringToInt(
      command_line->GetSwitchValueASCII(features::kSnapshotDelaySwitch),
      &delay_seconds);
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(
          &BrowserSidebarController::WriteSnapshot, weak_factory_.GetWeakPtr(),
          command_line->GetSwitchValuePath(features::kSnapshotSwitch)),
      base::Seconds(delay_seconds > 0 ? delay_seconds : 4));
}

void BrowserSidebarController::MaybeShowCommandBoxForDebugging() {
  const base::CommandLine* command_line =
      base::CommandLine::ForCurrentProcess();
  if (command_line->HasSwitch(features::kQuickEntrySwitch)) {
    // Only for a snapshot: everywhere else the box closes when the window
    // loses focus, as it always has.
    keep_box_open_for_debugging_ =
        command_line->HasSwitch(features::kSnapshotSwitch);
    const std::u16string text = base::UTF8ToUTF16(
        command_line->GetSwitchValueASCII(features::kQuickEntrySwitch));
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<BrowserSidebarController> self,
               const std::u16string& text) {
              if (self) {
                self->ShowCommandBox(text.empty()
                                         ? std::nullopt
                                         : std::optional<std::u16string>(text));
              }
            },
            weak_factory_.GetWeakPtr(), text),
        base::Seconds(2));
    if (command_line->HasSwitch(features::kQuickEntryEnterSwitch)) {
      base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
          FROM_HERE,
          base::BindOnce(
              [](base::WeakPtr<BrowserSidebarController> self) {
                if (self && self->command_box_) {
                  const ui::KeyEvent enter(ui::EventType::kKeyPressed,
                                           ui::VKEY_RETURN, ui::EF_NONE);
                  self->command_box_->HandleKeyEvent(nullptr, enter);
                }
              },
              weak_factory_.GetWeakPtr()),
          base::Seconds(7));
    }
  }
  if (command_line->HasSwitch(features::kPeekSwitch)) {
    const GURL url(command_line->GetSwitchValueASCII(features::kPeekSwitch));
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<BrowserSidebarController> self, const GURL& url) {
              if (!self || !self->peek_) {
                return;
              }
              content::WebContents* source = self->browser_view_->browser()
                                                 ->tab_strip_model()
                                                 ->GetActiveWebContents();
              if (source) {
                self->peek_->Show(source,
                                  content::OpenURLParams(
                                      url, content::Referrer(),
                                      WindowOpenDisposition::kNewForegroundTab,
                                      ui::PAGE_TRANSITION_LINK,
                                      /*is_renderer_initiated=*/false));
              }
            },
            weak_factory_.GetWeakPtr(), url),
        base::Seconds(2));
  }
}

void BrowserSidebarController::WriteSnapshot(const base::FilePath& path) {
  LogViewHierarchy(browser_view_);
  // From the compositor's frame, so the lists and the peek, which draw on
  // layers of their own, are in it.
  WriteCompositedViewSnapshot(browser_view_, path, base::DoNothing());
  // The box is a window of its own, so the window's picture does not hold it.
  if (command_box_widget_) {
    WriteViewSnapshot(command_box_widget_->GetRootView(),
                      path.InsertBeforeExtensionASCII("-box"), /*scale=*/2.f,
                      base::DoNothing());
  }
}

void BrowserSidebarController::ExecuteCommand(int command_id) {
  chrome::ExecuteCommand(browser_view_->browser(), command_id);
}

int ExtensionsDisplayMode(BrowserWindowInterface* browser) {
  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser);
  const bool has_sidebar = browser_view && browser_view->arcium_sidebar();
  return static_cast<int>(has_sidebar
                              ? ExtensionsToolbarDesktop::DisplayMode::kAutoHide
                              : ExtensionsToolbarDesktop::DisplayMode::kNormal);
}

}  // namespace arcium
