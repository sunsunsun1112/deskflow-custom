/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/filetransfer/MSWindowsFileBridge.h"

#include "base/Log.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <ObjBase.h>
#include <Ole2.h>
#include <OleAuto.h>
#include <ObjIdl.h>
#include <Shellapi.h>
#include <ShlGuid.h>
#include <ShObjIdl.h>
#include <ShlObj.h>
#include <KnownFolders.h>
#include <ExDisp.h>

#include <QDir>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace deskflow::filetransfer {

namespace {

constexpr UINT kMsgProbeStart = WM_APP + 101;
constexpr UINT kMsgProbeStop = WM_APP + 102;
constexpr UINT kMsgOverlayShow = WM_APP + 103;
constexpr UINT kMsgOverlayMove = WM_APP + 104;
constexpr UINT kMsgOverlayHide = WM_APP + 105;
constexpr UINT kWmCopyGlobalData = 0x0049;

UINT getDeskflowOwnershipClipboardFormat()
{
  static UINT s_fmt = RegisterClipboardFormatW(L"Deskflow Ownership");
  return s_fmt;
}

QStringList extractPathsFromHDrop(HDROP hDrop)
{
  QStringList result;
  if (hDrop == nullptr) {
    return result;
  }
  const UINT count = DragQueryFileW(hDrop, 0xFFFFFFFFu, nullptr, 0);
  result.reserve(static_cast<qsizetype>(count));
  for (UINT i = 0; i < count; ++i) {
    const UINT chars = DragQueryFileW(hDrop, i, nullptr, 0);
    if (chars == 0) {
      continue;
    }
    std::wstring buf(chars + 1, L'\0');
    if (DragQueryFileW(hDrop, i, buf.data(), chars + 1) > 0) {
      result.append(QString::fromWCharArray(buf.c_str()));
    }
  }
  return result;
}

HGLOBAL createDropFilesGlobal(const QStringList &localPaths, POINT dropPoint = {0, 0}, bool nonClient = false)
{
  size_t totalWChars = 1; // final double-NUL terminator
  std::vector<std::wstring> nativePaths;
  nativePaths.reserve(static_cast<size_t>(localPaths.size()));
  for (const QString &p : localPaths) {
    std::wstring ws = QDir::toNativeSeparators(p).toStdWString();
    totalWChars += ws.size() + 1;
    nativePaths.push_back(std::move(ws));
  }

  const size_t totalBytes = sizeof(DROPFILES) + totalWChars * sizeof(wchar_t);
  HGLOBAL hGlobal = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT | GMEM_DDESHARE, totalBytes);
  if (hGlobal == nullptr) {
    return nullptr;
  }

  auto *mem = static_cast<uint8_t *>(GlobalLock(hGlobal));
  if (mem == nullptr) {
    GlobalFree(hGlobal);
    return nullptr;
  }

  auto *df = reinterpret_cast<DROPFILES *>(mem);
  df->pFiles = sizeof(DROPFILES);
  df->pt = dropPoint;
  df->fNC = nonClient ? TRUE : FALSE;
  df->fWide = TRUE;

  auto *cursor = reinterpret_cast<wchar_t *>(mem + sizeof(DROPFILES));
  for (const auto &ws : nativePaths) {
    std::memcpy(cursor, ws.c_str(), (ws.size() + 1) * sizeof(wchar_t));
    cursor += ws.size() + 1;
  }
  *cursor = L'\0';

  GlobalUnlock(hGlobal);
  return hGlobal;
}

bool openClipboardWithRetry()
{
  for (int i = 0; i < 6; ++i) {
    if (OpenClipboard(nullptr)) {
      return true;
    }
    Sleep(5);
  }
  return false;
}

QString getDesktopFolderPath()
{
  PWSTR path = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &path)) && path != nullptr) {
    QString result = QString::fromWCharArray(path);
    CoTaskMemFree(path);
    return result;
  }
  return {};
}

QString queryExplorerWindowFolder(HWND rootHwnd)
{
  // Initialize COM in this thread if needed.
  const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool needUninit = SUCCEEDED(hrInit);

  QString folderPath;
  IShellWindows *shellWindows = nullptr;
  if (SUCCEEDED(CoCreateInstance(
          CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_IShellWindows, reinterpret_cast<void **>(&shellWindows)
      )) &&
      shellWindows != nullptr) {
    long count = 0;
    shellWindows->get_Count(&count);
    for (long i = 0; i < count && folderPath.isEmpty(); ++i) {
      VARIANT varIdx{};
      VariantInit(&varIdx);
      varIdx.vt = VT_I4;
      varIdx.lVal = i;

      IDispatch *disp = nullptr;
      if (SUCCEEDED(shellWindows->Item(varIdx, &disp)) && disp != nullptr) {
        IWebBrowserApp *webApp = nullptr;
        if (SUCCEEDED(disp->QueryInterface(IID_IWebBrowserApp, reinterpret_cast<void **>(&webApp))) &&
            webApp != nullptr) {
          SHANDLE_PTR hwndVal = 0;
          if (SUCCEEDED(webApp->get_HWND(&hwndVal)) &&
              reinterpret_cast<HWND>(static_cast<intptr_t>(hwndVal)) == rootHwnd) {
            IServiceProvider *sp = nullptr;
            if (SUCCEEDED(webApp->QueryInterface(IID_IServiceProvider, reinterpret_cast<void **>(&sp))) &&
                sp != nullptr) {
              IShellBrowser *browser = nullptr;
              if (SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_IShellBrowser, reinterpret_cast<void **>(&browser))) &&
                  browser != nullptr) {
                IShellView *view = nullptr;
                if (SUCCEEDED(browser->QueryActiveShellView(&view)) && view != nullptr) {
                  IFolderView *folderView = nullptr;
                  if (SUCCEEDED(view->QueryInterface(IID_IFolderView, reinterpret_cast<void **>(&folderView))) &&
                      folderView != nullptr) {
                    IPersistFolder2 *persistFolder = nullptr;
                    if (SUCCEEDED(folderView->GetFolder(
                            IID_IPersistFolder2, reinterpret_cast<void **>(&persistFolder)
                        )) &&
                        persistFolder != nullptr) {
                      LPITEMIDLIST pidl = nullptr;
                      if (SUCCEEDED(persistFolder->GetCurFolder(&pidl)) && pidl != nullptr) {
                        wchar_t buf[MAX_PATH * 4] = {};
                        if (SHGetPathFromIDListW(pidl, buf)) {
                          folderPath = QString::fromWCharArray(buf);
                        }
                        CoTaskMemFree(pidl);
                      }
                      persistFolder->Release();
                    }
                    folderView->Release();
                  }
                  view->Release();
                }
                browser->Release();
              }
              sp->Release();
            }
          }
          webApp->Release();
        }
        disp->Release();
      }
    }
    shellWindows->Release();
  }

  if (needUninit) {
    CoUninitialize();
  }
  return folderPath;
}

class EdgeProbeDropTarget final : public IDropTarget
{
public:
  using OnCapturedFn = std::function<void(const QStringList &)>;

  explicit EdgeProbeDropTarget(OnCapturedFn cb) : m_onCaptured(std::move(cb))
  {
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override
  {
    if (ppvObject == nullptr) {
      return E_POINTER;
    }
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDropTarget)) {
      *ppvObject = static_cast<IDropTarget *>(this);
      AddRef();
      return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override
  {
    return static_cast<ULONG>(++m_refCount);
  }

  ULONG STDMETHODCALLTYPE Release() override
  {
    const ULONG count = static_cast<ULONG>(--m_refCount);
    if (count == 0) {
      delete this;
    }
    return count;
  }

  HRESULT STDMETHODCALLTYPE DragEnter(IDataObject *pDataObj, DWORD, POINTL, DWORD *pdwEffect) override
  {
    if (pdwEffect != nullptr) {
      *pdwEffect = DROPEFFECT_COPY;
    }
    if (pDataObj == nullptr) {
      return S_OK;
    }

    FORMATETC fmt{};
    fmt.cfFormat = CF_HDROP;
    fmt.ptd = nullptr;
    fmt.dwAspect = DVASPECT_CONTENT;
    fmt.lindex = -1;
    fmt.tymed = TYMED_HGLOBAL;

    STGMEDIUM stg{};
    if (SUCCEEDED(pDataObj->GetData(&fmt, &stg))) {
      if (stg.tymed == TYMED_HGLOBAL && stg.hGlobal != nullptr) {
        auto *hDrop = static_cast<HDROP>(GlobalLock(stg.hGlobal));
        if (hDrop != nullptr) {
          QStringList paths = extractPathsFromHDrop(hDrop);
          GlobalUnlock(stg.hGlobal);
          if (!paths.isEmpty() && m_onCaptured) {
            m_onCaptured(paths);
          }
        }
      }
      ReleaseStgMedium(&stg);
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD *pdwEffect) override
  {
    if (pdwEffect != nullptr) {
      *pdwEffect = DROPEFFECT_COPY;
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE DragLeave() override
  {
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE Drop(IDataObject *, DWORD, POINTL, DWORD *pdwEffect) override
  {
    if (pdwEffect != nullptr) {
      *pdwEffect = DROPEFFECT_NONE;
    }
    return S_OK;
  }

private:
  std::atomic<long> m_refCount{1};
  OnCapturedFn m_onCaptured;
};

struct OverlayState
{
  std::wstring text;
};

LRESULT CALLBACK overlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
  if (msg == WM_PAINT) {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc{};
    GetClientRect(hwnd, &rc);

    HBRUSH bg = CreateSolidBrush(RGB(28, 32, 42));
    HPEN border = CreatePen(PS_SOLID, 1, RGB(88, 166, 255));
    HGDIOBJ oldBrush = SelectObject(hdc, bg);
    HGDIOBJ oldPen = SelectObject(hdc, border);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, 10, 10);
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(bg);
    DeleteObject(border);

    auto *state = reinterpret_cast<OverlayState *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (state != nullptr && !state->text.empty()) {
      HFONT font = CreateFontW(
          -14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
          CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
      );
      HGDIOBJ oldFont = SelectObject(hdc, font);
      SetBkMode(hdc, TRANSPARENT);
      SetTextColor(hdc, RGB(240, 246, 252));
      RECT textRc = rc;
      InflateRect(&textRc, -12, -4);
      DrawTextW(hdc, state->text.c_str(), -1, &textRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
      SelectObject(hdc, oldFont);
      DeleteObject(font);
    }

    EndPaint(hwnd, &ps);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

MSWindowsFileBridge::MSWindowsFileBridge() = default;

MSWindowsFileBridge::~MSWindowsFileBridge()
{
  if (m_started.load()) {
    if (m_uiThreadId != 0) {
      PostThreadMessageW(m_uiThreadId, WM_QUIT, 0, 0);
    }
    if (m_uiThread.joinable()) {
      m_uiThread.join();
    }
  }
}

void MSWindowsFileBridge::ensureUiThread()
{
  if (m_started.exchange(true)) {
    std::unique_lock lock(m_mutex);
    m_cv.wait(lock, [this]() { return m_ready.load(); });
    return;
  }

  m_uiThread = std::thread([this]() { uiThreadMain(); });
  std::unique_lock lock(m_mutex);
  m_cv.wait(lock, [this]() { return m_ready.load(); });
}

void MSWindowsFileBridge::uiThreadMain()
{
  OleInitialize(nullptr);

  MSG initMsg{};
  PeekMessageW(&initMsg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

  HINSTANCE hInst = GetModuleHandleW(nullptr);

  // Register probe window class
  WNDCLASSEXW probeCls{};
  probeCls.cbSize = sizeof(probeCls);
  probeCls.lpfnWndProc = DefWindowProcW;
  probeCls.hInstance = hInst;
  probeCls.lpszClassName = L"DeskflowDragProbeWindow";
  RegisterClassExW(&probeCls);

  HWND probeHwnd = CreateWindowExW(
      WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, probeCls.lpszClassName, L"", WS_POPUP, 0, 0,
      16, 16, nullptr, nullptr, hInst, nullptr
  );
  if (probeHwnd != nullptr) {
    SetLayeredWindowAttributes(probeHwnd, 0, 1, LWA_ALPHA);
    ChangeWindowMessageFilterEx(probeHwnd, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(probeHwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(probeHwnd, kWmCopyGlobalData, MSGFLT_ALLOW, nullptr);
  }

  auto *dropTarget = new EdgeProbeDropTarget([this, probeHwnd](const QStringList &paths) {
    if (probeHwnd != nullptr) {
      ShowWindow(probeHwnd, SW_HIDE);
    }
    {
      std::scoped_lock lock(m_mutex);
      if (m_probeInProgress) {
        m_probePaths = paths;
        m_probeCaptured = true;
      }
    }
    m_cv.notify_all();
  });

  if (probeHwnd != nullptr) {
    const HRESULT hr = RegisterDragDrop(probeHwnd, dropTarget);
    if (FAILED(hr)) {
      LOG_WARN("RegisterDragDrop failed for edge probe window: 0x%08lx", static_cast<unsigned long>(hr));
    }
  }

  // Register overlay window class
  WNDCLASSEXW overlayCls{};
  overlayCls.cbSize = sizeof(overlayCls);
  overlayCls.lpfnWndProc = overlayWndProc;
  overlayCls.hInstance = hInst;
  overlayCls.lpszClassName = L"DeskflowDragOverlayWindow";
  RegisterClassExW(&overlayCls);

  OverlayState overlayState;
  HWND overlayHwnd = CreateWindowExW(
      WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
      overlayCls.lpszClassName, L"", WS_POPUP, 0, 0, 280, 36, nullptr, nullptr, hInst, nullptr
  );
  if (overlayHwnd != nullptr) {
    SetWindowLongPtrW(overlayHwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&overlayState));
    SetLayeredWindowAttributes(overlayHwnd, 0, 232, LWA_ALPHA);
  }

  {
    std::scoped_lock lock(m_mutex);
    m_uiThreadId = GetCurrentThreadId();
    m_ready.store(true);
  }
  m_cv.notify_all();

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (msg.message == kMsgProbeStart && probeHwnd != nullptr) {
      const int x = static_cast<int>(static_cast<intptr_t>(msg.wParam));
      const int y = static_cast<int>(static_cast<intptr_t>(msg.lParam));
      SetWindowPos(probeHwnd, HWND_TOPMOST, x - 8, y - 8, 16, 16, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else if (msg.message == kMsgProbeStop && probeHwnd != nullptr) {
      ShowWindow(probeHwnd, SW_HIDE);
    } else if (msg.message == kMsgOverlayShow && overlayHwnd != nullptr) {
      int32_t ox = 0;
      int32_t oy = 0;
      {
        std::scoped_lock lock(m_mutex);
        overlayState.text = m_overlayLabel.toStdWString();
        ox = m_overlayX;
        oy = m_overlayY;
      }
      const int width = std::clamp(static_cast<int>(overlayState.text.size()) * 9 + 36, 160, 420);
      SetWindowPos(overlayHwnd, HWND_TOPMOST, ox + 18, oy + 18, width, 34, SWP_NOACTIVATE | SWP_SHOWWINDOW);
      InvalidateRect(overlayHwnd, nullptr, TRUE);
    } else if (msg.message == kMsgOverlayMove && overlayHwnd != nullptr) {
      const int x = static_cast<int>(static_cast<intptr_t>(msg.wParam));
      const int y = static_cast<int>(static_cast<intptr_t>(msg.lParam));
      SetWindowPos(overlayHwnd, HWND_TOPMOST, x + 18, y + 18, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    } else if (msg.message == kMsgOverlayHide && overlayHwnd != nullptr) {
      ShowWindow(overlayHwnd, SW_HIDE);
    } else {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }

  if (probeHwnd != nullptr) {
    RevokeDragDrop(probeHwnd);
    DestroyWindow(probeHwnd);
  }
  dropTarget->Release();
  if (overlayHwnd != nullptr) {
    DestroyWindow(overlayHwnd);
  }
  OleUninitialize();
}

QStringList MSWindowsFileBridge::getClipboardFiles()
{
  if (!IsClipboardFormatAvailable(CF_HDROP)) {
    return {};
  }
  // Ignore clipboard entries that Deskflow itself placed after receiving remote files.
  if (IsClipboardFormatAvailable(getDeskflowOwnershipClipboardFormat())) {
    return {};
  }
  if (!openClipboardWithRetry()) {
    return {};
  }
  QStringList paths;
  HANDLE data = GetClipboardData(CF_HDROP);
  if (data != nullptr) {
    auto *hDrop = static_cast<HDROP>(GlobalLock(data));
    if (hDrop != nullptr) {
      paths = extractPathsFromHDrop(hDrop);
      GlobalUnlock(data);
    }
  }
  CloseClipboard();
  return paths;
}

bool MSWindowsFileBridge::setClipboardFiles(const QStringList &localPaths)
{
  if (localPaths.isEmpty()) {
    return false;
  }
  HGLOBAL dropMem = createDropFilesGlobal(localPaths);
  if (dropMem == nullptr) {
    return false;
  }
  HGLOBAL ownerMem = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, 1);
  if (ownerMem == nullptr) {
    GlobalFree(dropMem);
    return false;
  }

  if (!openClipboardWithRetry()) {
    GlobalFree(dropMem);
    GlobalFree(ownerMem);
    return false;
  }

  EmptyClipboard();
  bool ok = true;
  if (SetClipboardData(CF_HDROP, dropMem) == nullptr) {
    GlobalFree(dropMem);
    ok = false;
  }
  if (SetClipboardData(getDeskflowOwnershipClipboardFormat(), ownerMem) == nullptr) {
    GlobalFree(ownerMem);
  }
  CloseClipboard();
  return ok;
}

bool MSWindowsFileBridge::probeActiveFileDrag(int32_t cursorX, int32_t cursorY, QStringList &outPaths)
{
  outPaths.clear();
  ensureUiThread();
  if (m_uiThreadId == 0) {
    return false;
  }

  {
    std::scoped_lock lock(m_mutex);
    m_probeInProgress = true;
    m_probeCaptured = false;
    m_probePaths.clear();
  }

  PostThreadMessageW(
      m_uiThreadId, kMsgProbeStart, static_cast<WPARAM>(static_cast<intptr_t>(cursorX)),
      static_cast<LPARAM>(static_cast<intptr_t>(cursorY))
  );

  // Nudge the cursor by 0px so Windows OLE immediately re-evaluates the window under the pointer.
  INPUT nudge{};
  nudge.type = INPUT_MOUSE;
  nudge.mi.dwFlags = MOUSEEVENTF_MOVE;
  nudge.mi.dx = 0;
  nudge.mi.dy = 0;
  SendInput(1, &nudge, sizeof(nudge));

  bool captured = false;
  {
    std::unique_lock lock(m_mutex);
    m_cv.wait_for(lock, std::chrono::milliseconds(75), [this]() { return m_probeCaptured; });
    captured = m_probeCaptured;
    if (captured) {
      outPaths = m_probePaths;
    }
    m_probeInProgress = false;
  }

  PostThreadMessageW(m_uiThreadId, kMsgProbeStop, 0, 0);
  return captured && !outPaths.isEmpty();
}

void MSWindowsFileBridge::cancelLocalDrag()
{
  // Send Escape + Left button up so source Explorer exits DoDragDrop cleanly without moving/deleting files.
  INPUT inputs[3]{};
  inputs[0].type = INPUT_KEYBOARD;
  inputs[0].ki.wVk = VK_ESCAPE;
  inputs[1].type = INPUT_KEYBOARD;
  inputs[1].ki.wVk = VK_ESCAPE;
  inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
  inputs[2].type = INPUT_MOUSE;
  inputs[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;
  SendInput(3, inputs, sizeof(INPUT));
}

void MSWindowsFileBridge::showDragOverlay(const QString &label, int32_t x, int32_t y)
{
  ensureUiThread();
  if (m_uiThreadId == 0) {
    return;
  }
  {
    std::scoped_lock lock(m_mutex);
    m_overlayLabel = label;
    m_overlayX = x;
    m_overlayY = y;
  }
  PostThreadMessageW(m_uiThreadId, kMsgOverlayShow, 0, 0);
}

void MSWindowsFileBridge::updateDragOverlay(int32_t x, int32_t y)
{
  if (!m_ready.load() || m_uiThreadId == 0) {
    return;
  }
  PostThreadMessageW(
      m_uiThreadId, kMsgOverlayMove, static_cast<WPARAM>(static_cast<intptr_t>(x)),
      static_cast<LPARAM>(static_cast<intptr_t>(y))
  );
}

void MSWindowsFileBridge::hideDragOverlay()
{
  if (!m_ready.load() || m_uiThreadId == 0) {
    return;
  }
  PostThreadMessageW(m_uiThreadId, kMsgOverlayHide, 0, 0);
}

DropTargetInfo MSWindowsFileBridge::resolveDropTarget(int32_t x, int32_t y)
{
  DropTargetInfo info;
  info.dropX = x;
  info.dropY = y;
  info.kind = DropTargetInfo::Kind::Application;

  POINT pt{x, y};
  HWND hwnd = WindowFromPoint(pt);
  if (hwnd == nullptr) {
    const QString desktop = getDesktopFolderPath();
    if (!desktop.isEmpty()) {
      info.kind = DropTargetInfo::Kind::Desktop;
      info.folderPath = desktop;
    }
    return info;
  }

  HWND root = GetAncestor(hwnd, GA_ROOT);
  if (root == nullptr) {
    root = hwnd;
  }

  wchar_t clsName[128] = {};
  GetClassNameW(root, clsName, 128);
  const std::wstring cls(clsName);

  if (cls == L"Progman" || cls == L"WorkerW") {
    const QString desktop = getDesktopFolderPath();
    if (!desktop.isEmpty()) {
      info.kind = DropTargetInfo::Kind::Desktop;
      info.folderPath = desktop;
      return info;
    }
  } else if (cls == L"CabinetWClass" || cls == L"ExploreWClass") {
    const QString explorerDir = queryExplorerWindowFolder(root);
    if (!explorerDir.isEmpty()) {
      info.kind = DropTargetInfo::Kind::Folder;
      info.folderPath = explorerDir;
      return info;
    }
  }

  return info;
}

bool MSWindowsFileBridge::deliverDroppedFilesToApp(const QStringList &localPaths, int32_t dropX, int32_t dropY)
{
  if (localPaths.isEmpty()) {
    return false;
  }

  // Always stage into clipboard as well so users can immediately Ctrl+V into any app.
  setClipboardFiles(localPaths);

  POINT pt{dropX, dropY};
  HWND hwnd = WindowFromPoint(pt);
  if (hwnd == nullptr) {
    return false;
  }

  // Walk up to find a window accepting WM_DROPFILES (WS_EX_ACCEPTFILES).
  HWND target = hwnd;
  while (target != nullptr) {
    const LONG_PTR exStyle = GetWindowLongPtrW(target, GWL_EXSTYLE);
    if ((exStyle & WS_EX_ACCEPTFILES) != 0) {
      POINT clientPt = pt;
      ScreenToClient(target, &clientPt);
      HGLOBAL hDrop = createDropFilesGlobal(localPaths, clientPt, false);
      if (hDrop != nullptr) {
        if (PostMessageW(target, WM_DROPFILES, reinterpret_cast<WPARAM>(hDrop), 0)) {
          return true;
        }
        GlobalFree(hDrop);
      }
      break;
    }
    target = GetParent(target);
  }

  return false;
}

void MSWindowsFileBridge::triggerSyntheticPaste()
{
  INPUT inputs[4]{};
  inputs[0].type = INPUT_KEYBOARD;
  inputs[0].ki.wVk = VK_CONTROL;
  inputs[1].type = INPUT_KEYBOARD;
  inputs[1].ki.wVk = 'V';
  inputs[2].type = INPUT_KEYBOARD;
  inputs[2].ki.wVk = 'V';
  inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
  inputs[3].type = INPUT_KEYBOARD;
  inputs[3].ki.wVk = VK_CONTROL;
  inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
  SendInput(4, inputs, sizeof(INPUT));
}

} // namespace deskflow::filetransfer
