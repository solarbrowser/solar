/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Services.h"
#include "solar/gui/Wire.h"

// The browser's side of a window's pages: which pages' processes (renderers) there are, which one the window shows, the history of the window (the browser keeps it: the pages' processes
// come and go), and where a navigation goes. A renderer is made for one site: a navigation to another site is not its to do, so another renderer is started for it and takes the window when
// it has committed to the document (the old one is ended then); a page that took the window over on its own could take another site's account with it.
namespace solar::gui {

// What starts and ends the renderers (processes): kept apart so that a test can have the page's end be threads.
struct Launcher {
  // Starts a renderer for `url` with its two connections (the window's and the network's: the renderer's ends, which this takes over), and returns what it is called by (-1: it could not).
  std::function<long(int windowFd, int networkFd, const std::string& url)> start;
  // Waits for the renderer to end for a moment, ends it if it has not, and returns its exit code.
  std::function<int(long)> finish;
  // The GPU's process, which all the pages draw through, for the task manager (-1, or not given: there is none).
  std::function<long()> gpuProcess;
};

class Session {
 public:
  struct Events {
    // A message of a renderer, from a thread of the session's: the window takes it on its own. `fd` came with it (the window owns it then).
    std::function<void(uint32_t host, uint8_t type, std::string bytes, int fd)> message;
    // A renderer is gone, from a thread of the session's. `fatal`: it was the one the window showed, or the window shows none and there is none to come.
    std::function<void(uint32_t host, bool fatal)> gone;
    // A download is to be asked about: where it is to be kept (the suggestion is a full path); the answer is ChooseDownloadPath. From a thread of the session's.
    std::function<void(uint32_t id, const std::string& suggested)> askSave;
    // A page that may use the camera asks for one (the answer is DialogAnswered with the stream's number), or for the list of them (labels only where `named`). From a
    // thread of the session's.
    std::function<void(uint32_t host, uint32_t request, const std::string& device)> openCamera;
    std::function<void(uint32_t host, uint32_t request, const std::string& device)> openMicrophone;
    std::function<void(uint32_t host, uint32_t request, bool camerasNamed, bool microphonesNamed)> listDevices;
    // A notification for a page, by a key that says whose it is (answered with NotificationEvent).
    std::function<void(uint64_t key, const std::string& title, const std::string& body, const std::string& replaces)> notify;
    std::function<void(uint64_t key)> closeNotification;
    // The picture-in-picture window of a page: opened, shown a picture, or closed (op 0, 1, 2; the bytes of the Pip message after the op).
    std::function<void(uint32_t host, uint8_t op, const std::string& bytes)> pip;
    // A page that may read the clipboard asks for it: the answer is ClipboardText. From a thread of the session's.
    std::function<void(uint32_t host, uint32_t request)> readClipboard;
    // A page's file input was activated: the user is to be shown the files; the answer is FilesPicked. From a thread of the session's.
    std::function<void(uint32_t host, uint32_t request, const std::string& accept, bool multiple)> pickFiles;
    // The window shows this renderer now (0: a tab that has no page yet, or none).
    std::function<void(uint32_t host)> shown;
  };

  // `allowFiles`: the pages may be taken to files of this machine (the window was started with one).
  Session(BrowserServices& services, Launcher launcher, Events events, bool allowFiles);
  ~Session();
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  // The first page, for the address the window was started with.
  void Open(const std::string& url);
  // The user asks for an address, or a step along the history (the page's own back and forward come to the same).
  void Go(const std::string& url);
  // What the user answered to what a page asked (the id of the state's "dialog"), and where the permissions decided are kept.
  void AnswerDialog(uint32_t id, bool ok, const std::string& text);
  void SetPermissionsFile(const std::string& path);
  // Whether there is anywhere to show a question: not in a full screen page, which has no interface.
  void SetDialogsShown(bool shown);
  // What finds where the computer is (LocatePosition), for the origins allowed to know.
  using Locator = std::function<void(std::function<void(bool, std::string)>)>;
  void SetLocator(Locator locator);
  void Back();
  void Forward();
  void Reload();
  // The print panel, for the page in front; what the interface says there: other options (a new preview), save, or cancel.
  void Print();
  void PrintPanel(const std::string& what, const std::string& options);
  // The notice about DRM of the tab in front is closed; `never` again for its site.
  void CloseDrmNotice(bool never);
  // The tabs: a new one (for an address, or the browser's page for a new tab when it is empty) which is shown at once, the one with this number ended (the last one ends the window: `gone` is told
  // with `fatal`), the one with this number shown, and the next or the one before it shown (`delta` 1 or -1).
  void NewTab(const std::string& address);
  // The page of the browser at this address is shown: in the tab that already has it, or in a new one.
  void ShowPage(const std::string& address);
  // The settings, at one of its sections ("about", "history", "bookmarks", "privacy"); what a settings page that has just come asks for.
  void ShowSettings(const std::string& section);
  std::string TakeSettingsSection();
  // The page in front is marked, or no more.
  void ToggleBookmark();
  // The tabs of the last time, the one at `front` in front.
  void Restore(const std::vector<std::string>& addresses, size_t front);
  // {"permissions":[{"origin","what","state"}]}
  std::string PermissionsJson() const;
  void RemovePermission(const std::string& origin, const std::string& what);
  void DefaultZoomChanged();
  // "history", "cookies", "sitedata", "bookmarks" or "reset" (all of those, the permissions and the settings).
  void ClearData(const std::string& what);
  void CloseTab(uint32_t tab);
  // The number of the tab that is shown (0: none).
  uint32_t activeTab() const;
  void Activate(uint32_t tab);
  void CycleTab(int delta);
  // The page of the shown tab is made larger or smaller (`step` 1 or -1 along the levels, 0 for 100%): it is laid out for a window that is that much smaller, and drawn that much larger. What was
  // chosen is kept for the site, so that its other pages and tabs have it. The factor of the shown tab (1 is 100%).
  void Zoom(int step);
  // Downloads: what was asked for that is a file and not a page is kept in the user's folder of downloads, and the interface is told how far it is. The path of one that is finished (empty for
  // others), one that is ended before it is done, and the list made empty of the ones that are over.
  std::string DownloadPath(uint32_t id) const;
  // Where the user chose a download is to be kept (empty: it is not wanted).
  void ChooseDownloadPath(uint32_t id, const std::string& path);
  // Files dragged from outside and dropped on the page at x, y (the page's own measure).
  void FilesDropped(uint32_t host, int x, int y, const std::vector<std::string>& paths);
  // What the window answers to what it was asked for a page (openCamera, openMicrophone, listDevices).
  void DialogAnswered(uint32_t host, uint32_t request, bool ok, const std::string& text);
  // Whether the page of the host has a camera running: the interface shows it on the tab.
  void SetCapturing(uint32_t host, bool camera, bool microphone);
  // "show", "click", "close" or "error"; a click also shows the tab.
  void NotificationEvent(uint64_t key, const std::string& what);
  // What was done in the picture-in-picture window, for the page whose it is.
  void PipEvent(uint32_t host, const std::string& what, uint32_t width, uint32_t height);
  void ClipboardText(uint32_t host, uint32_t request, const std::string& text);
  // What the user picked (nothing where it was cancelled): read here and given to the page.
  void FilesPicked(uint32_t host, uint32_t request, const std::vector<std::string>& paths);
  // Whether the renderer is the one of the page of the downloads (solar://downloads/).
  bool IsDownloadsPage(uint32_t host) const;
  // The task manager (solar://taskmanager/): whether the renderer is its, and what it is told: the processes of the tabs and of the browser, how much memory each uses, as the json it shows.
  bool IsTaskManagerPage(uint32_t host) const;
  std::string TasksJson() const;
  void CancelDownload(uint32_t id);
  void ClearDownloads();
  double ActiveZoom() const;
  // The tab is put at this place among the tabs (0 is the first).
  void MoveTab(uint32_t tab, size_t index);
  // A tab is pinned (kept small at the start of the tabs, for what is always at hand) or not.
  void PinTab(uint32_t tab, bool pinned);
  // A tab is put in a group (0: a new one; negative: out of its group). The tabs of a group are side by side.
  void GroupTab(uint32_t tab, int group);
  void EditGroup(uint32_t group, const std::string& name, int color);
  void ToggleGroup(uint32_t group);
  void Ungroup(uint32_t group);
  void CloseGroup(uint32_t group);
  void DuplicateTab(uint32_t tab);
  // Whether the interface draws the window's own buttons (the system's bar is not there), and whether the window is maximized: the interface is told.
  void SetWindowFlags(bool controls, bool maximized);
  // The browser's interface: its renderer is started (`geometry` is the size it is told first, a Resize message's bytes) and told the state of the browser as it changes. It is not a page of
  // the window's history; what it says (Handle) is the window's to act on. 0 while there is none.
  // `address` says which layout of the interface it is (kChromeAddress, kSideTabsAddress); one that is already there is ended and replaced.
  void OpenChrome(const std::string& geometry, const std::string& address = "solar://chrome/");
  uint32_t chrome() const;
  // Whether the renderer is the one of the settings page (solar://settings/), which may change the settings.
  bool IsSettings(uint32_t host) const;
  bool IsNewTabPage(uint32_t host) const;
  void SendChrome(wire::ToRenderer type, const std::string& bytes);
  // The title the shown page has (for the interface).
  void SetTitle(uint32_t host, const std::string& title);
  // The interface asks to be told the state again (it has just started).
  void PushState();
  // The page of a renderer has sound playing, or has not any now (told by the window: the interface marks the tab).
  void SetSounding(uint32_t host, bool sounding);

  // The renderer the window shows (0: none yet).
  uint32_t current() const;
  // To one renderer, or to all (the size of the window, which is kept for the ones that come).
  bool Send(uint32_t host, wire::ToRenderer type, const std::string& bytes);
  void Broadcast(wire::ToRenderer type, const std::string& bytes);
  // What a renderer says that is the session's to answer (a navigation, a commit, a step along the history, its storage): from the window's thread. False for the rest.
  bool Handle(uint32_t host, uint8_t type, const std::string& bytes);

  // Ends every renderer; the exit code of the one that was shown last.
  int Close();

  // The history, for looking at (and for tests).
  std::vector<std::string> Entries() const;
  int Index() const;

  struct Impl;

 private:
  std::shared_ptr<Impl> impl_;
};

}  // namespace solar::gui
