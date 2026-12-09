#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <string>
#include <vector>
#include <sstream>
#include <algorithm>
#include <ctime>
#include <cstdint>
#include <cctype>
#include <cwctype>
#include <fstream>
#include <cstdio>
#include <objbase.h>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "advapi32.lib")

// Firebase web API key is public client configuration, not a privileged secret.
static const wchar_t* API_KEY = L"AIzaSyCHsJlbsTdaDw3xOTfM5usiS6GMVL-udxM";
static const wchar_t* PROJECT = L"exfin-oms-production";
static const wchar_t* AGENT_VERSION = L"0.1.0";
static const UINT_PTR SAMPLE_TIMER = 1001;
static const UINT SAMPLE_INTERVAL_MS = 60000;
static const DWORD IDLE_THRESHOLD_SECONDS = 300;

static HWND g_window = nullptr, g_email = nullptr, g_password = nullptr, g_notice = nullptr;
static HWND g_status = nullptr, g_start = nullptr, g_stop = nullptr;
static std::wstring g_uid, g_idToken, g_refreshToken, g_employeeCode, g_employeeName;
static bool g_monitoring = false;
static DWORD g_lastRefreshTick = 0;
static std::wstring g_dataDir;

static std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring out(n ? n : 0, L'\0');
    if (n > 1) { MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), n); out.resize(n - 1); }
    return out;
}
static std::string narrow(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string out(n ? n : 0, '\0');
    if (n > 1) { WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, out.data(), n, nullptr, nullptr); out.resize(n - 1); }
    return out;
}
static std::string jsonEscape(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        switch (c) { case '"': o += "\\\""; break; case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break; case '\r': o += "\\r"; break; case '\t': o += "\\t"; break;
        default: if (c >= 0x20) o += static_cast<char>(c); }
    }
    return o;
}
static std::string jsonString(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t p = json.find(needle); if (p == std::string::npos) return {};
    p = json.find(':', p + needle.size()); if (p == std::string::npos) return {};
    p = json.find('"', p + 1); if (p == std::string::npos) return {};
    std::string out; bool esc = false;
    for (++p; p < json.size(); ++p) {
        char c = json[p];
        if (esc) { out += c == 'n' ? '\n' : c; esc = false; }
        else if (c == '\\') esc = true;
        else if (c == '"') break;
        else out += c;
    }
    return out;
}
static std::string firestoreString(const std::string& json, const std::string& key) {
    std::string needle = std::string(1, '"') + key + std::string(1, '"');
    size_t p = json.find(needle); if (p == std::string::npos) return {};
    std::string typedKey = std::string(1, '"') + "stringValue" + std::string(1, '"');
    p = json.find(typedKey, p + needle.size()); if (p == std::string::npos) return {};
    p = json.find(':', p); if (p == std::string::npos) return {};
    p = json.find('"', p + 1); if (p == std::string::npos) return {};
    std::string out; bool esc = false;
    for (++p; p < json.size(); ++p) {
        char ch = json[p];
        if (esc) { out += ch == 'n' ? '\n' : ch; esc = false; }
        else if (ch == '\\') esc = true;
        else if (ch == '"') break;
        else out += ch;
    }
    return out;
}
static std::wstring appFolder() {
    wchar_t base[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::wstring p = n ? base : L".";
    p += L"\\EXFINOMS\\DesktopAgent";
    CreateDirectoryW((p.substr(0, p.find_last_of(L'\\'))).c_str(), nullptr);
    CreateDirectoryW(p.c_str(), nullptr);
    return p;
}
static std::wstring tokenFile() { return appFolder() + L"\\refresh.dat"; }
static std::wstring queueFile() { return appFolder() + L"\\pending-activity.dat"; }
static bool saveRefreshToken(const std::wstring& token) {
    DATA_BLOB in{ static_cast<DWORD>(token.size() * sizeof(wchar_t)), reinterpret_cast<BYTE*>(const_cast<wchar_t*>(token.data())) }, out{};
    if (!CryptProtectData(&in, L"EXFIN OMS refresh token", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
    HANDLE f = CreateFileW(tokenFile().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (f == INVALID_HANDLE_VALUE) { LocalFree(out.pbData); return false; }
    DWORD written = 0; bool ok = WriteFile(f, out.pbData, out.cbData, &written, nullptr) && written == out.cbData;
    CloseHandle(f); SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData); return ok;
}
static std::wstring loadRefreshToken() {
    HANDLE f = CreateFileW(tokenFile().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    DWORD size = GetFileSize(f, nullptr); if (!size || size > 8192) { CloseHandle(f); return {}; }
    std::vector<BYTE> bytes(size); DWORD got = 0; ReadFile(f, bytes.data(), size, &got, nullptr); CloseHandle(f);
    DATA_BLOB in{ got, bytes.data() }, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::wstring token(reinterpret_cast<wchar_t*>(out.pbData), out.cbData / sizeof(wchar_t));
    SecureZeroMemory(out.pbData, out.cbData); LocalFree(out.pbData); return token;
}
struct HttpResult { DWORD status = 0; std::string body; };
static HttpResult https(const wchar_t* host, const std::wstring& path, const wchar_t* method, const std::string& body, const std::wstring& bearer = {}, const wchar_t* contentType = L"application/json") {
    HttpResult result;
    HINTERNET session = WinHttpOpen(L"EXFIN-OMS-Windows-Agent/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return result;
    WinHttpSetTimeouts(session, 5000, 5000, 8000, 8000);
    HINTERNET connect = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!connect) { WinHttpCloseHandle(session); return result; }
    HINTERNET req = WinHttpOpenRequest(connect, method, path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (req) {
        std::wstring headers = L"Content-Type: "; headers += contentType; headers += L"\r\n";
        if (!bearer.empty()) { headers += L"Authorization: Bearer "; headers += bearer; headers += L"\r\n"; }
        WinHttpAddRequestHeaders(req, headers.c_str(), static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
        BOOL sent = WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
            static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0);
        if (sent && WinHttpReceiveResponse(req, nullptr)) {
            DWORD size = sizeof(result.status);
            WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &result.status, &size, WINHTTP_NO_HEADER_INDEX);
            DWORD available = 0;
            while (WinHttpQueryDataAvailable(req, &available) && available) {
                std::vector<char> buf(available); DWORD read = 0;
                if (!WinHttpReadData(req, buf.data(), available, &read) || !read) break;
                result.body.append(buf.data(), read);
            }
        }
        WinHttpCloseHandle(req);
    }
    WinHttpCloseHandle(connect); WinHttpCloseHandle(session); return result;
}
static std::wstring queryKey() { return L"?key=" + std::wstring(API_KEY); }
static bool refreshIdToken() {
    if (g_refreshToken.empty()) return false;
    std::string form = "grant_type=refresh_token&refresh_token=" + narrow(g_refreshToken);
    auto r = https(L"securetoken.googleapis.com", L"/v1/token" + queryKey(), L"POST", form, {}, L"application/x-www-form-urlencoded");
    if (r.status != 200) return false;
    auto id = jsonString(r.body, "id_token"), refresh = jsonString(r.body, "refresh_token");
    if (id.empty()) return false;
    g_idToken = widen(id); if (!refresh.empty()) { g_refreshToken = widen(refresh); saveRefreshToken(g_refreshToken); }
    g_lastRefreshTick = GetTickCount();
    return true;
}
static std::wstring resolveEmployeeEmail(const std::wstring& loginId) {
    std::wstring normalized=loginId;
    normalized.erase(std::remove_if(normalized.begin(),normalized.end(),[](wchar_t ch){ return iswspace(ch)!=0; }),normalized.end());
    std::transform(normalized.begin(),normalized.end(),normalized.begin(),[](wchar_t ch){ return static_cast<wchar_t>(towlower(ch)); });
    if (normalized.empty() || normalized.find_first_of(L"/?#") != std::wstring::npos) return {};
    std::wstring p=L"/v1/projects/"+std::wstring(PROJECT)+L"/databases/(default)/documents/login_ids/"+normalized+queryKey();
    auto r=https(L"firestore.googleapis.com",p,L"GET",{});
    if(r.status!=200) return {};
    return widen(firestoreString(r.body,"email"));
}
static bool login(const std::wstring& emailOrLoginId, const std::wstring& password) {
    std::wstring email = emailOrLoginId.find(L'@') != std::wstring::npos ? emailOrLoginId : resolveEmployeeEmail(emailOrLoginId);
    if (email.empty()) return false;
    std::string payload = "{\"email\":\"" + jsonEscape(narrow(email)) + "\",\"password\":\"" + jsonEscape(narrow(password)) + "\",\"returnSecureToken\":true}";
    auto r = https(L"identitytoolkit.googleapis.com", L"/v1/accounts:signInWithPassword" + queryKey(), L"POST", payload);
    if (r.status != 200) return false;
    auto uid = jsonString(r.body, "localId"), id = jsonString(r.body, "idToken"), refresh = jsonString(r.body, "refreshToken");
    if (uid.empty() || id.empty() || refresh.empty()) return false;
    g_uid = widen(uid); g_idToken = widen(id); g_refreshToken = widen(refresh);
    if (!saveRefreshToken(g_refreshToken)) return false;
    // Registration is fetched with the employee's own Firebase ID token. No service-account key is present.
    std::wstring p = L"/v1/projects/" + std::wstring(PROJECT) + L"/databases/(default)/documents/registrations/" + g_uid + queryKey();
    auto profile = https(L"firestore.googleapis.com", p, L"GET", {}, g_idToken);
    if (profile.status != 200) return false;
    g_employeeCode = widen(firestoreString(profile.body, "employeeCode"));
    g_employeeName = widen(firestoreString(profile.body, "name"));
    if (g_employeeName.empty()) g_employeeName = widen(firestoreString(profile.body, "employeeName"));
    std::string status = firestoreString(profile.body, "status");
    std::transform(status.begin(), status.end(), status.begin(), [](unsigned char c){ return static_cast<char>(tolower(c)); });
    if (status != "approved" && status != "active" && status != "approved / active") return false;
    return !g_employeeCode.empty();
}
static std::string isoNow() {
    SYSTEMTIME t{}; GetSystemTime(&t);
    char b[40]; sprintf_s(b, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);
    return b;
}
static std::string computerName() {
    wchar_t b[MAX_COMPUTERNAME_LENGTH + 1]{}; DWORD n = MAX_COMPUTERNAME_LENGTH + 1;
    if (!GetComputerNameW(b, &n)) return "Windows PC";
    return narrow(b);
}
static DWORD idleSeconds() {
    LASTINPUTINFO i{ sizeof(i) }; if (!GetLastInputInfo(&i)) return 0;
    return (GetTickCount() - i.dwTime) / 1000;
}
static std::string foregroundProcess() {
    HWND w = GetForegroundWindow(); if (!w) return "unknown";
    DWORD pid = 0; GetWindowThreadProcessId(w, &pid); if (!pid) return "unknown";
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid); if (!p) return "unknown";
    wchar_t path[MAX_PATH]{}; DWORD n = MAX_PATH;
    BOOL ok = QueryFullProcessImageNameW(p, 0, path, &n); CloseHandle(p);
    if (!ok) return "unknown";
    std::wstring name(path); size_t slash = name.find_last_of(L"\\/");
    if (slash != std::wstring::npos) name = name.substr(slash + 1);
    return narrow(name);
}
static std::wstring randomId();
static std::string readEncryptedQueue() {
    HANDLE f=CreateFileW(queueFile().c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_HIDDEN,nullptr);
    if(f==INVALID_HANDLE_VALUE) return {};
    DWORD size=GetFileSize(f,nullptr);
    if(size==INVALID_FILE_SIZE || size>10*1024*1024){CloseHandle(f);return {};}
    std::vector<BYTE> bytes(size); DWORD got=0; ReadFile(f,bytes.data(),size,&got,nullptr); CloseHandle(f);
    if(!got) return {};
    DATA_BLOB in{got,bytes.data()},out{};
    if(!CryptUnprotectData(&in,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out)) return {};
    std::string plain(reinterpret_cast<char*>(out.pbData),out.cbData);
    SecureZeroMemory(out.pbData,out.cbData); LocalFree(out.pbData); return plain;
}
static bool writeEncryptedQueue(const std::string& plain) {
    if (plain.empty()) { DeleteFileW(queueFile().c_str()); return true; }
    DATA_BLOB in{static_cast<DWORD>(plain.size()),reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))},out{};
    if(!CryptProtectData(&in,L"EXFIN OMS queued desktop activity",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out)) return false;
    std::wstring temp=queueFile()+L".tmp";
    HANDLE f=CreateFileW(temp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_HIDDEN,nullptr);
    if(f==INVALID_HANDLE_VALUE){LocalFree(out.pbData);return false;}
    DWORD written=0; bool ok=WriteFile(f,out.pbData,out.cbData,&written,nullptr)&&written==out.cbData;
    FlushFileBuffers(f); CloseHandle(f); SecureZeroMemory(out.pbData,out.cbData); LocalFree(out.pbData);
    if(ok) ok=MoveFileExW(temp.c_str(),queueFile().c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
    if(!ok) DeleteFileW(temp.c_str());
    return ok;
}
static bool queueActivityEvent(const std::string& json) {
    std::string queue=readEncryptedQueue();
    if(queue.size()>5*1024*1024) return false;
    queue += narrow(randomId()) + "\t" + json + "\n";
    return writeEncryptedQueue(queue);
}
static std::wstring randomId() {
    GUID g{}; CoCreateGuid(&g); wchar_t b[64]{};
    StringFromGUID2(g, b, 64); std::wstring s(b);
    s.erase(std::remove(s.begin(), s.end(), L'{'), s.end());
    s.erase(std::remove(s.begin(), s.end(), L'}'), s.end());
    s.erase(std::remove(s.begin(), s.end(), L'-'), s.end()); return s;
}
static bool writeDocument(const std::wstring& collection, const std::wstring& docId, const std::string& json, const wchar_t* method) {
    std::wstring p = L"/v1/projects/" + std::wstring(PROJECT) + L"/databases/(default)/documents/" + collection;
    if (wcscmp(method,L"PATCH")==0) p += L"/" + docId + queryKey();
    else if (!docId.empty()) p += L"?documentId=" + docId + L"&key=" + API_KEY;
    else p += queryKey();
    auto r = https(L"firestore.googleapis.com", p, method, json, g_idToken);
    return (r.status >= 200 && r.status < 300) || (wcscmp(method,L"POST")==0 && r.status==409);
}
static bool flushQueuedActivity() {
    std::string queue=readEncryptedQueue(), remaining;
    if(queue.empty()) return true;
    size_t pos=0;
    while(pos<queue.size()) {
        size_t end=queue.find('\n',pos); if(end==std::string::npos) end=queue.size();
        std::string line=queue.substr(pos,end-pos); pos=end+1;
        if(line.empty()) continue;
        size_t tab=line.find('\t');
        if(tab==std::string::npos){continue;}
        std::wstring id=widen(line.substr(0,tab));
        std::string payload=line.substr(tab+1);
        if(!writeDocument(L"desktop_monitoring_events",id,payload,L"POST")) {
            remaining += line + "\n";
            if(pos<queue.size()) remaining += queue.substr(pos);
            break;
        }
    }
    return writeEncryptedQueue(remaining) && remaining.empty();
}
static void registerStartup() {
    wchar_t exe[MAX_PATH]{}; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring command = L"\"" + std::wstring(exe) + L"\"";
    HKEY key{}; if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(key, L"EXFIN OMS Desktop Monitor", 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()), static_cast<DWORD>((command.size()+1)*sizeof(wchar_t)));
        RegCloseKey(key);
    }
}
static bool consentAccepted() {
    HKEY key{}; DWORD value=0, size=sizeof(value);
    if (RegOpenKeyExW(HKEY_CURRENT_USER,L"Software\\EXFIN OMS\\DesktopAgent",0,KEY_QUERY_VALUE,&key)!=ERROR_SUCCESS) return false;
    bool ok=RegQueryValueExW(key,L"ConsentAccepted",nullptr,nullptr,reinterpret_cast<BYTE*>(&value),&size)==ERROR_SUCCESS && value==1;
    RegCloseKey(key); return ok;
}
static void saveConsent() {
    HKEY key{}; DWORD value=1;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,L"Software\\EXFIN OMS\\DesktopAgent",0,nullptr,0,KEY_SET_VALUE,nullptr,&key,nullptr)==ERROR_SUCCESS) {
        RegSetValueExW(key,L"ConsentAccepted",0,REG_DWORD,reinterpret_cast<const BYTE*>(&value),sizeof(value)); RegCloseKey(key);
    }
}
static void clearConsentAndStartup() {
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER,L"Software\\EXFIN OMS\\DesktopAgent",0,KEY_SET_VALUE,&key)==ERROR_SUCCESS) {
        RegDeleteValueW(key,L"ConsentAccepted"); RegCloseKey(key);
    }
    if (RegOpenKeyExW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",0,KEY_SET_VALUE,&key)==ERROR_SUCCESS) {
        RegDeleteValueW(key,L"EXFIN OMS Desktop Monitor"); RegCloseKey(key);
    }
}
static void setStatus(const std::wstring& s) { if (g_status) SetWindowTextW(g_status, s.c_str()); }
static void sampleAndUpload() {
    if (!g_monitoring) return;
    if ((g_idToken.empty() || GetTickCount() - g_lastRefreshTick > 45 * 60 * 1000) && !refreshIdToken()) { g_monitoring = false; setStatus(L"Sign-in expired. Please sign in again."); return; }
    DWORD idle = idleSeconds(); bool isIdle = idle >= IDLE_THRESHOLD_SECONDS;
    std::string process = isIdle ? "" : foregroundProcess();
    std::string sampled = isoNow(), uid = narrow(g_uid), code = narrow(g_employeeCode);
    std::string deviceJson = "{\"fields\":{"
        "\"uid\":{\"stringValue\":\"" + jsonEscape(uid) + "\"},"
        "\"employeeCode\":{\"stringValue\":\"" + jsonEscape(code) + "\"},"
        "\"employeeName\":{\"stringValue\":\"" + jsonEscape(narrow(g_employeeName)) + "\"},"
        "\"computerName\":{\"stringValue\":\"" + jsonEscape(computerName()) + "\"},"
        "\"agentVersion\":{\"stringValue\":\"" + narrow(AGENT_VERSION) + "\"},"
        "\"status\":{\"stringValue\":\"online\"},"
        "\"lastSeenAt\":{\"timestampValue\":\"" + sampled + "\"}}}";
    std::string eventJson = "{\"fields\":{"
        "\"uid\":{\"stringValue\":\"" + jsonEscape(uid) + "\"},"
        "\"employeeCode\":{\"stringValue\":\"" + jsonEscape(code) + "\"},"
        "\"sampledAt\":{\"timestampValue\":\"" + sampled + "\"},"
        "\"state\":{\"stringValue\":\"" + std::string(isIdle ? "idle" : "active") + "\"},"
        "\"idleSeconds\":{\"integerValue\":\"" + std::to_string(idle) + "\"},"
        "\"foregroundProcess\":{\"stringValue\":\"" + jsonEscape(process) + "\"},"
        "\"computerName\":{\"stringValue\":\"" + jsonEscape(computerName()) + "\"},"
        "\"agentVersion\":{\"stringValue\":\"" + narrow(AGENT_VERSION) + "\"}}}";
    bool queued = queueActivityEvent(eventJson);
    bool deviceOk = writeDocument(L"desktop_monitoring_devices", g_uid, deviceJson, L"PATCH");
    bool eventsOk = flushQueuedActivity();
    bool ok = queued && deviceOk && eventsOk;
    setStatus(ok ? (isIdle ? L"Monitoring: idle (5-minute threshold)" : L"Monitoring: active")
                 : L"Network unavailable or upload pending. Activity is encrypted locally and will retry.");
}
static void startMonitoring() {
    if (g_refreshToken.empty() && g_idToken.empty()) { setStatus(L"Please sign in first."); return; }
    g_monitoring = true; saveConsent(); registerStartup(); setStatus(L"Monitoring started. Sampling every 60 seconds.");
    sampleAndUpload(); SetTimer(g_window, SAMPLE_TIMER, SAMPLE_INTERVAL_MS, nullptr);
}
static void createControls(HWND w) {
    HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    auto label = [&](const wchar_t* t,int x,int y,int width,int height=22){ HWND h=CreateWindowW(L"STATIC",t,WS_CHILD|WS_VISIBLE,x,y,width,height,w,nullptr,nullptr,nullptr); SendMessageW(h,WM_SETFONT,(WPARAM)font,TRUE); return h; };
    label(L"EXFIN OMS — Windows Activity Monitor",24,18,460,28);
    label(L"Sign in with your existing employee account",24,58,420);
    label(L"Employee email or Login ID",24,94,260); g_email=CreateWindowW(L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_BORDER|ES_AUTOHSCROLL,24,116,350,26,w,(HMENU)101,nullptr,nullptr);
    label(L"Password (used only to sign in; not stored)",24,150,420); g_password=CreateWindowW(L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_BORDER|ES_PASSWORD|ES_AUTOHSCROLL,24,172,350,26,w,(HMENU)102,nullptr,nullptr);
    g_notice=CreateWindowW(L"BUTTON",L"I have read the employee monitoring notice and agree to start.",WS_CHILD|WS_VISIBLE|BS_AUTOCHECKBOX,24,212,560,26,w,(HMENU)103,nullptr,nullptr);
    label(L"Collected: foreground app process name, active/idle state and timestamps.",24,246,570,22);
    label(L"Not collected: screenshots, keystrokes, passwords, clipboard, page contents or window titles.",24,268,650,22);
    label(L"Idle after 5 minutes. Samples are sent every 60 seconds over HTTPS.",24,290,560,22);
    CreateWindowW(L"BUTTON",L"Sign in",WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,24,332,100,30,w,(HMENU)104,nullptr,nullptr);
    g_start=CreateWindowW(L"BUTTON",L"Start monitoring",WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,136,332,150,30,w,(HMENU)105,nullptr,nullptr);
    g_stop=CreateWindowW(L"BUTTON",L"Stop",WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,298,332,90,30,w,(HMENU)106,nullptr,nullptr);
    HWND exitButton=CreateWindowW(L"BUTTON",L"Exit",WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,398,332,90,30,w,(HMENU)107,nullptr,nullptr); SendMessageW(exitButton,WM_SETFONT,(WPARAM)font,TRUE);
    g_status=label(L"Not monitoring",24,378,600,28);
    for(HWND h : {g_email,g_password,g_notice,g_start,g_stop}) SendMessageW(h,WM_SETFONT,(WPARAM)font,TRUE);
}
static LRESULT CALLBACK wndProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_CREATE) { g_window=w; createControls(w); return 0; }
    if (m == WM_COMMAND) {
        switch (LOWORD(wp)) {
        case 104: {
            wchar_t email[256]{}, password[256]{};
            GetWindowTextW(g_email,email,256); GetWindowTextW(g_password,password,256);
            setStatus(L"Signing in and verifying employee account...");
            bool ok = login(email,password); SecureZeroMemory(password,sizeof(password)); SetWindowTextW(g_password,L"");
            if (ok) setStatus(L"Signed in as " + g_employeeCode + L". Read and acknowledge the notice to continue.");
            else setStatus(L"Sign-in failed or employee account is not approved. Check details and try again.");
            return 0;
        }
        case 105:
            if (SendMessageW(g_notice,BM_GETCHECK,0,0) != BST_CHECKED) { setStatus(L"Please acknowledge the employee notice first."); return 0; }
            if (g_refreshToken.empty() && g_idToken.empty()) { setStatus(L"Please sign in first."); return 0; }
            startMonitoring(); return 0;
        case 106:
            g_monitoring=false; KillTimer(w,SAMPLE_TIMER); clearConsentAndStartup(); setStatus(L"Monitoring stopped. Automatic start at next Windows login is disabled."); return 0;
        case 107: DestroyWindow(w); return 0;
        }
    }
    if (m == WM_TIMER && wp == SAMPLE_TIMER) { sampleAndUpload(); return 0; }
    if (m == WM_CLOSE) { ShowWindow(w,SW_HIDE); return 0; }
    if (m == WM_DESTROY) { KillTimer(w,SAMPLE_TIMER); PostQuitMessage(0); return 0; }
    return DefWindowProcW(w,m,wp,lp);
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE, PWSTR,int show) {
    g_dataDir=appFolder(); g_refreshToken=loadRefreshToken();
    WNDCLASSW wc{}; wc.lpfnWndProc=wndProc; wc.hInstance=instance; wc.lpszClassName=L"EXFINOMSDesktopAgent"; wc.hCursor=LoadCursor(nullptr,IDC_ARROW); wc.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);
    RegisterClassW(&wc);
    HWND w=CreateWindowW(wc.lpszClassName,L"EXFIN OMS Windows Monitor",WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX, CW_USEDEFAULT,CW_USEDEFAULT,720,490,nullptr,nullptr,instance,nullptr);
    if (!w) return 1;
    ShowWindow(w,show); UpdateWindow(w);
    if (!g_refreshToken.empty() && refreshIdToken()) { if (consentAccepted()) { SendMessageW(g_notice,BM_SETCHECK,BST_CHECKED,0); startMonitoring(); } else setStatus(L"Saved secure sign-in found. Review the notice and start monitoring."); }
    MSG msg{}; while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
    return 0;
}
