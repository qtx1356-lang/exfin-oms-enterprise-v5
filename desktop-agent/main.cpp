#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <bcrypt.h>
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
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "advapi32.lib")

// Firebase web API key is public client configuration, not a privileged secret.
static const wchar_t* API_KEY = L"AIzaSyCHsJlbsTdaDw3xOTfM5usiS6GMVL-udxM";
static const wchar_t* PROJECT = L"exfin-oms-production";
#ifndef EXFIN_AGENT_VERSION
#define EXFIN_AGENT_VERSION L"0.2.6"
#endif
static const wchar_t* AGENT_VERSION = EXFIN_AGENT_VERSION;
static const UINT_PTR SAMPLE_TIMER = 1001;
static const UINT SAMPLE_INTERVAL_MS = 15000;
static const DWORD IDLE_THRESHOLD_SECONDS = 300;

static HWND g_window = nullptr, g_name = nullptr, g_mobile = nullptr, g_notice = nullptr;
static HWND g_status = nullptr, g_register = nullptr;
static const UINT WM_EXFIN_TRAY = WM_APP + 41;
static const UINT TRAY_ICON_ID = 1;
static bool g_trayAdded = false, g_locationPromptShown = false;
static HWND g_office = nullptr, g_wfh = nullptr, g_startSession = nullptr, g_locationTitle = nullptr;
static std::wstring g_uid, g_idToken, g_refreshToken, g_employeeCode, g_employeeName;
static std::wstring g_sessionId, g_workLocation;
static std::string g_sessionStart, g_lastHeartbeat;
static ULONGLONG g_sessionStartTicks = 0, g_lastHeartbeatTicks = 0;
static ULONGLONG g_windowsBootTicks = 0;
static std::string g_windowsBootIso;
static bool g_approvalKnownAtStartup = false;
static bool g_initialApprovalDecisionPending = true;
static bool g_monitoring = false, g_approved = false;
static const UINT_PTR APPROVAL_TIMER = 1002;
static void setStatus(const std::wstring& s);
static bool consentAccepted();
static void startMonitoring(const std::wstring& location);
static void showWorkLocationPrompt();
static void addTrayIcon();
static void removeTrayIcon();
static void closeSession(const char* reason);
static void recoverPreviousSession();
static ULONGLONG currentFileTimeTicks();
static bool saveSessionState();
static bool updateSession(const char* status, const std::string& heartbeat, const std::string& endAt, ULONGLONG durationSeconds, const wchar_t* method);
static std::string computerName();
static std::string isoNow();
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
static std::string jsonStringAt(const std::string& json, const std::string& key, size_t from) {
    std::string needle="\"" + key + "\"";
    size_t p=json.find(needle,from); if(p==std::string::npos) return {};
    p=json.find(':',p+needle.size()); if(p==std::string::npos) return {};
    p=json.find('"',p+1); if(p==std::string::npos) return {};
    std::string out; bool esc=false;
    for(++p;p<json.size();++p){char ch=json[p];if(esc){out+=ch=='n'?'\n':ch;esc=false;}else if(ch=='\\')esc=true;else if(ch=='"')break;else out+=ch;}
    return out;
}
static std::string jsonReleaseObjectAt(const std::string& json, size_t memberPos) {
    size_t start = json.rfind("{\"url\":", memberPos);
    if (start == std::string::npos) return {};
    int depth = 0;
    bool inString = false, escaped = false;
    for (size_t i = start; i < json.size(); ++i) {
        char ch = json[i];
        if (inString) {
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == '"') inString = false;
            continue;
        }
        if (ch == '"') inString = true;
        else if (ch == '{') ++depth;
        else if (ch == '}' && --depth == 0) return json.substr(start, i - start + 1);
    }
    return {};
}
static bool parseVersion(const std::string& value, unsigned long& major, unsigned long& minor, unsigned long& patch) {
    return sscanf_s(value.c_str(),"%lu.%lu.%lu",&major,&minor,&patch)==3;
}
static std::string sha256File(const std::wstring& path) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{}; if(!GetFileSizeEx(file,&size) || size.QuadPart<=0 || size.QuadPart>100*1024*1024){CloseHandle(file);return {};}
    std::vector<BYTE> data(static_cast<size_t>(size.QuadPart)); DWORD got=0;
    bool readOk=ReadFile(file,data.data(),static_cast<DWORD>(data.size()),&got,nullptr) && got==data.size(); CloseHandle(file);
    if(!readOk) return {};
    BCRYPT_ALG_HANDLE alg=nullptr; BCRYPT_HASH_HANDLE hash=nullptr; DWORD objectSize=0,hashSize=0,returned=0;
    if(BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0) return {};
    BCryptGetProperty(alg,BCRYPT_OBJECT_LENGTH,reinterpret_cast<PUCHAR>(&objectSize),sizeof(objectSize),&returned,0);
    BCryptGetProperty(alg,BCRYPT_HASH_LENGTH,reinterpret_cast<PUCHAR>(&hashSize),sizeof(hashSize),&returned,0);
    std::vector<BYTE> object(objectSize),digest(hashSize);
    bool ok=BCryptCreateHash(alg,&hash,object.data(),objectSize,nullptr,0,0)>=0
        && BCryptHashData(hash,data.data(),static_cast<ULONG>(data.size()),0)>=0
        && BCryptFinishHash(hash,digest.data(),hashSize,0)>=0;
    if(hash) BCryptDestroyHash(hash); BCryptCloseAlgorithmProvider(alg,0);
    if(!ok) return {};
    static const char* hex="0123456789abcdef"; std::string out;
    for(BYTE b:digest){out+=hex[b>>4];out+=hex[b&15];} return out;
}
static bool downloadHttpsFile(const std::wstring& url,const std::wstring& destination) {
    URL_COMPONENTS parts{}; parts.dwStructSize=sizeof(parts);
    parts.dwSchemeLength=static_cast<DWORD>(-1); parts.dwHostNameLength=static_cast<DWORD>(-1);
    parts.dwUrlPathLength=static_cast<DWORD>(-1); parts.dwExtraInfoLength=static_cast<DWORD>(-1);
    if(!WinHttpCrackUrl(url.c_str(),0,0,&parts) || parts.nScheme!=INTERNET_SCHEME_HTTPS) return false;
    std::wstring host(parts.lpszHostName,parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath,parts.dwUrlPathLength);
    if(parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo,parts.dwExtraInfoLength);
    HINTERNET session=WinHttpOpen(L"EXFIN-OMS-Windows-Agent/" EXFIN_AGENT_VERSION,WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0);
    if(!session) return false;
    WinHttpSetTimeouts(session,5000,5000,15000,30000);
    HINTERNET connect=WinHttpConnect(session,host.c_str(),parts.nPort,0);
    HINTERNET request=connect?WinHttpOpenRequest(connect,L"GET",path.c_str(),nullptr,WINHTTP_NO_REFERER,WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE):nullptr;
    bool ok=false;
    if(request && WinHttpSendRequest(request,WINHTTP_NO_ADDITIONAL_HEADERS,0,WINHTTP_NO_REQUEST_DATA,0,0,0) && WinHttpReceiveResponse(request,nullptr)) {
        DWORD status=0,statusSize=sizeof(status);
        WinHttpQueryHeaders(request,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,WINHTTP_HEADER_NAME_BY_INDEX,&status,&statusSize,WINHTTP_NO_HEADER_INDEX);
        if(status==200) {
            HANDLE out=CreateFileW(destination.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
            if(out!=INVALID_HANDLE_VALUE) {
                ok=true; DWORD available=0;
                while(WinHttpQueryDataAvailable(request,&available) && available) {
                    std::vector<BYTE> buffer(available); DWORD gotBytes=0;
                    if(!WinHttpReadData(request,buffer.data(),available,&gotBytes) || !gotBytes){ok=false;break;}
                    DWORD written=0; if(!WriteFile(out,buffer.data(),gotBytes,&written,nullptr)||written!=gotBytes){ok=false;break;}
                }
                FlushFileBuffers(out); CloseHandle(out);
                if(!ok) DeleteFileW(destination.c_str());
            }
        }
    }
    if(request) WinHttpCloseHandle(request); if(connect) WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
    return ok;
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
static std::wstring sessionStateFile() { return appFolder() + L"\\session-state.dat"; }
static std::wstring uidFile() { return appFolder() + L"\\device-uid.dat"; }
static void saveUid() { std::ofstream out(uidFile(),std::ios::binary|std::ios::trunc); if(out) out<<narrow(g_uid); }
static std::wstring loadUid() { std::ifstream in(uidFile(),std::ios::binary); std::string value; if(in) std::getline(in,value); return widen(value); }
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
    HINTERNET session = WinHttpOpen(L"EXFIN-OMS-Windows-Agent/" EXFIN_AGENT_VERSION, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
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
static void checkForAgentUpdate() {
    auto response=https(L"api.github.com",L"/repos/qtx1356-lang/exfin-oms-enterprise-v5/releases?per_page=50",L"GET",{});
    if(response.status!=200) return;
    const std::string prefix="windows-agent-v";
    std::string release, tag;
    size_t tagPos=0;
    while((tagPos=response.body.find("\"tag_name\"",tagPos))!=std::string::npos) {
        std::string candidate=jsonReleaseObjectAt(response.body,tagPos);
        std::string candidateTag=jsonString(candidate,"tag_name");
        if(candidateTag.rfind(prefix,0)==0) { release=candidate; tag=candidateTag; break; }
        tagPos+=10;
    }
    if(release.empty()) return;
    std::string version=tag.substr(prefix.size());
    unsigned long a=0,b=0,d=0,ca=0,cb=0,cd=0;
    if(!parseVersion(version,a,b,d) || !parseVersion(narrow(AGENT_VERSION),ca,cb,cd)) return;
    if(a<ca || (a==ca && b<cb) || (a==ca && b==cb && d<=cd)) return;
    size_t assetPos=release.find("\"EXFINOMS.exe\"");
    if(assetPos==std::string::npos) return;
    std::string url=jsonStringAt(release,"browser_download_url",assetPos);
    std::string releaseNotes=jsonString(release,"body");
    size_t hashPos=releaseNotes.find("SHA256:");
    if(url.empty() || hashPos==std::string::npos) return;
    std::string expected=releaseNotes.substr(hashPos+7);
    while(!expected.empty() && (expected.front()==' ' || expected.front()=='\r' || expected.front()=='\n')) expected.erase(expected.begin());
    while(!expected.empty() && (expected.back()==' ' || expected.back()=='\r' || expected.back()=='\n')) expected.pop_back();
    if(expected.size()!=64) return;
    std::wstring prompt=L"A new EXFIN OMS Windows Monitor version "+widen(version)+L" is available. Install it now?";
    if(MessageBoxW(g_window,prompt.c_str(),L"Windows monitor update",MB_ICONINFORMATION|MB_YESNO|MB_DEFBUTTON1)!=IDYES) return;
    std::wstring downloaded=appFolder()+L"\\EXFINOMS-update.exe";
    if(!downloadHttpsFile(widen(url),downloaded)) { MessageBoxW(g_window,L"The update could not be downloaded. Please try again later.",L"Update failed",MB_ICONWARNING|MB_OK); return; }
    std::string actual=sha256File(downloaded);
    std::transform(actual.begin(),actual.end(),actual.begin(),[](unsigned char ch){return static_cast<char>(tolower(ch));});
    std::transform(expected.begin(),expected.end(),expected.begin(),[](unsigned char ch){return static_cast<char>(tolower(ch));});
    if(actual.empty() || actual!=expected) {
        DeleteFileW(downloaded.c_str());
        MessageBoxW(g_window,L"The downloaded update failed its SHA-256 integrity check and was not installed.",L"Update verification failed",MB_ICONERROR|MB_OK); return;
    }
    wchar_t current[MAX_PATH]{}; GetModuleFileNameW(nullptr,current,MAX_PATH);
    std::wstring script=appFolder()+L"\\apply-update.cmd";
    std::wofstream out(script,std::ios::binary|std::ios::trunc);
    if(!out) return;
    out<<L"@echo off\r\n"
       <<L"setlocal\r\n"
       <<L"for /L %%i in (1,1,30) do (\r\n"
       <<L"  copy /Y \""<<downloaded<<L"\" \""<<current<<L"\" > nul 2>&1 && goto updated\r\n"
       <<L"  timeout /t 1 /nobreak > nul\r\n"
       <<L")\r\n"
       <<L"echo Update failed. The previous version was not replaced. > \""<<appFolder()<<L"\\update-failed.txt\"\r\n"
       <<L"exit /b 1\r\n"
       <<L":updated\r\n"
       <<L"del /Q \""<<downloaded<<L"\" > nul 2>&1\r\n"
       <<L"start \"\" \""<<current<<L"\"\r\n";
    out.close();
    std::wstring command=L"/c \"\""+script+L"\"\"";
    STARTUPINFOW si{}; si.cb=sizeof(si); PROCESS_INFORMATION pi{};
    if(CreateProcessW(L"C:\\Windows\\System32\\cmd.exe",command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess); ExitProcess(0);
    }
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
static bool ensureAnonymousSession() {
    if (!g_refreshToken.empty() && refreshIdToken()) return true;
    auto r = https(L"identitytoolkit.googleapis.com", L"/v1/accounts:signUp" + queryKey(), L"POST",
        "{\"returnSecureToken\":true}");
    if (r.status != 200) return false;
    auto uid=jsonString(r.body,"localId"), id=jsonString(r.body,"idToken"), refresh=jsonString(r.body,"refreshToken");
    if(uid.empty() || id.empty() || refresh.empty()) return false;
    g_uid=widen(uid); g_idToken=widen(id); g_refreshToken=widen(refresh);
    saveUid(); return saveRefreshToken(g_refreshToken);
}
static bool submitRegistration(const std::wstring& name,const std::wstring& mobile) {
    if(!ensureAnonymousSession()) return false;
    g_employeeName=name;
    g_employeeCode=L"PC-"+g_uid.substr(0,8);
    std::string json="{\"fields\":{";
    json += "\"uid\":{\"stringValue\":\""+jsonEscape(narrow(g_uid))+"\"},";
    json += "\"name\":{\"stringValue\":\""+jsonEscape(narrow(name))+"\"},";
    json += "\"mobile\":{\"stringValue\":\""+jsonEscape(narrow(mobile))+"\"},";
    json += "\"computerName\":{\"stringValue\":\""+jsonEscape(computerName())+"\"},";
    json += "\"deviceCode\":{\"stringValue\":\""+jsonEscape(narrow(g_employeeCode))+"\"},";
    json += "\"status\":{\"stringValue\":\"pending\"},";
    json += "\"noticeAccepted\":{\"booleanValue\":true},";
    json += "\"createdAt\":{\"timestampValue\":\""+isoNow()+"\"}}}";
    std::wstring path=L"/v1/projects/"+std::wstring(PROJECT)+L"/databases/(default)/documents/desktop_monitoring_registrations";
    path+=L"?documentId="+g_uid+L"&key="+API_KEY;
    auto r=https(L"firestore.googleapis.com",path,L"POST",json,g_idToken);
    return (r.status>=200 && r.status<300) || r.status==409;
}
static std::string getRegistrationStatus() {
    if(g_uid.empty() || g_idToken.empty()) return {};
    std::wstring path=L"/v1/projects/"+std::wstring(PROJECT)+L"/databases/(default)/documents/desktop_monitoring_registrations/"+g_uid+queryKey();
    auto r=https(L"firestore.googleapis.com",path,L"GET",{},g_idToken);
    if(r.status!=200) return {};
    std::string status=firestoreString(r.body,"status");
    std::string name=firestoreString(r.body,"name");
    if(!name.empty()) g_employeeName=widen(name);
    std::string code=firestoreString(r.body,"deviceCode");
    if(!code.empty()) g_employeeCode=widen(code);
    std::transform(status.begin(),status.end(),status.begin(),[](unsigned char ch){return static_cast<char>(tolower(ch));});
    return status;
}
static void checkApproval() {
    if(g_uid.empty()) return;
    if(g_idToken.empty() || GetTickCount()-g_lastRefreshTick>45*60*1000) {
      if(!refreshIdToken()) {
        setStatus(L"Cannot reconnect to the approved computer registration yet. Retrying automatically."); return;
      }
    }
    std::string status=getRegistrationStatus();
    if(!status.empty() && g_initialApprovalDecisionPending) {
        // If network authentication was unavailable during Windows startup,
        // retain the boot-time start only when the first successful approval
        // check confirms this device was already approved.
        g_approvalKnownAtStartup = (status == "approved");
        g_initialApprovalDecisionPending = false;
    }
    if(!status.empty()) { ShowWindow(g_name,SW_HIDE); ShowWindow(g_mobile,SW_HIDE); ShowWindow(g_register,SW_HIDE); }
    if(status=="approved") {
        g_approved=true;
        recoverPreviousSession();
        if(!g_sessionId.empty()) {
            setStatus(L"Reconnecting to close the previous Windows session before starting a new one...");
            SetTimer(g_window,APPROVAL_TIMER,30000,nullptr);
            return;
        }
        KillTimer(g_window,APPROVAL_TIMER);
        if(consentAccepted()) showWorkLocationPrompt();
        else setStatus(L"Approved. Monitoring will start after the notice is acknowledged.");
    } else if(status=="rejected") {
        g_approved=false; KillTimer(g_window,APPROVAL_TIMER);
        setStatus(L"Registration was not approved. Please contact your administrator.");
    } else if(status=="pending") {
        setStatus(L"Registration submitted. Waiting for Admin approval...");
    } else {
        setStatus(L"Unable to check approval yet. Retrying automatically.");
    }
}
static std::string isoNow() {
    SYSTEMTIME t{}; GetSystemTime(&t);
    char b[40]; sprintf_s(b, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);
    return b;
}
static std::string isoFromFileTimeTicks(ULONGLONG ticks) {
    ULARGE_INTEGER value{}; value.QuadPart=ticks;
    FILETIME ft{value.LowPart,value.HighPart}; SYSTEMTIME t{};
    if(!FileTimeToSystemTime(&ft,&t)) return isoNow();
    char b[40]; sprintf_s(b,"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);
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
static std::wstring lowerProcessName(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(),
        [](wchar_t ch) { return static_cast<wchar_t>(towlower(ch)); });
    return value;
}
static std::string processNameForWindow(HWND window) {
    if (!window) return {};
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (!pid) return {};
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    wchar_t path[32768]{};
    DWORD length = static_cast<DWORD>(sizeof(path) / sizeof(path[0]));
    BOOL ok = process && QueryFullProcessImageNameW(process, 0, path, &length);
    std::wstring name;
    if (ok) {
        name.assign(path, length);
    } else {
        // Some foreground windows deny process-query access. Ask Windows for
        // the executable associated with the window as a fallback.
        DWORD moduleLength = GetWindowModuleFileNameW(window, path,
            static_cast<UINT>(sizeof(path) / sizeof(path[0])));
        if (moduleLength > 0 && moduleLength < sizeof(path) / sizeof(path[0])) {
            name.assign(path, moduleLength);
            ok = true;
        }
    }
    if (ok) {
        size_t slash = name.find_last_of(L"\\/");
        if (slash != std::wstring::npos) name = name.substr(slash + 1);
    }
    if (ok && lowerProcessName(name) == L"applicationframehost.exe") {
        // UWP apps such as Snipping Tool can present their foreground surface
        // through ApplicationFrameHost. Resolve its AppUserModelID when Windows
        // exposes it, without reading window titles or app contents.
        using GetAppUserModelIdFn = LONG (WINAPI*)(HANDLE, UINT32*, PWSTR);
        HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
        auto getAppId = kernel ? reinterpret_cast<GetAppUserModelIdFn>(
            GetProcAddress(kernel, "GetApplicationUserModelId")) : nullptr;
        if (getAppId) {
            UINT32 appIdLength = 0;
            LONG status = getAppId(process, &appIdLength, nullptr);
            if (status == ERROR_INSUFFICIENT_BUFFER && appIdLength > 1 && appIdLength < 2048) {
                std::wstring appId(appIdLength, L'\0');
                if (getAppId(process, &appIdLength, appId.data()) == ERROR_SUCCESS) {
                    appId.resize(wcsnlen_s(appId.c_str(), appId.size()));
                    std::wstring lowerId = lowerProcessName(appId);
                    if (lowerId.find(L"screensketch") != std::wstring::npos ||
                        lowerId.find(L"snippingtool") != std::wstring::npos ||
                        lowerId.find(L"screenclippinghost") != std::wstring::npos) {
                        name = L"SnippingTool.exe";
                    }
                }
            }
        }
    }
    if (process) CloseHandle(process);
    return name.empty() ? std::string() : narrow(name);
}
static std::string foregroundProcess() {
    HWND foreground = GetForegroundWindow();
    if (!foreground) return "unknown";
    HWND root = GetAncestor(foreground, GA_ROOT);
    HWND rootOwner = GetAncestor(foreground, GA_ROOTOWNER);
    HWND candidates[] = {
        foreground,
        root,
        rootOwner,
        root ? GetLastActivePopup(root) : nullptr
    };
    std::string frameHost;
    for (HWND candidate : candidates) {
        if (!candidate) continue;
        std::string name = processNameForWindow(candidate);
        if (name.empty()) continue;
        std::string lower = name;
        std::transform(lower.begin(), lower.end(), lower.begin(),
            [](unsigned char ch) { return static_cast<char>(tolower(ch)); });
        if (lower == "applicationframehost.exe") {
            frameHost = name;
            continue;
        }
        return name;
    }
    // Keep the visible Windows app-frame host identifiable if its package ID
    // cannot be queried; never send an empty process name for an active sample.
    return frameHost.empty() ? "unknown" : frameHost;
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
    if ((g_idToken.empty() || GetTickCount() - g_lastRefreshTick > 45 * 60 * 1000) && !refreshIdToken()) { setStatus(L"Connection unavailable. Monitoring is temporarily paused; automatic retry remains active."); return; }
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
    ULONGLONG nowTicks=currentFileTimeTicks();
    ULONGLONG sessionSeconds=nowTicks>g_sessionStartTicks ? (nowTicks-g_sessionStartTicks)/10000000ULL : 0;
    g_lastHeartbeat=sampled; g_lastHeartbeatTicks=nowTicks; saveSessionState();
    bool sessionOk=updateSession("active",sampled,"",sessionSeconds,L"PATCH");
    bool ok = queued && deviceOk && eventsOk && sessionOk;
    setStatus(ok ? (isIdle ? L"Monitoring: idle (5-minute threshold)" : L"Monitoring: active")
                 : L"Network unavailable or upload pending. Activity is encrypted locally and will retry.");
}
static ULONGLONG currentFileTimeTicks() {
    FILETIME ft{}; GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER value{}; value.LowPart=ft.dwLowDateTime; value.HighPart=ft.dwHighDateTime;
    return value.QuadPart;
}
static std::string sessionJson(const char* status, const std::string& heartbeat, const std::string& endAt, ULONGLONG durationSeconds) {
    std::string json="{\"fields\":{";
    json += "\"uid\":{\"stringValue\":\""+jsonEscape(narrow(g_uid))+"\"},";
    json += "\"employeeCode\":{\"stringValue\":\""+jsonEscape(narrow(g_employeeCode))+"\"},";
    json += "\"employeeName\":{\"stringValue\":\""+jsonEscape(narrow(g_employeeName))+"\"},";
    json += "\"computerName\":{\"stringValue\":\""+jsonEscape(computerName())+"\"},";
    json += "\"location\":{\"stringValue\":\""+jsonEscape(narrow(g_workLocation))+"\"},";
    json += std::string("\"status\":{\"stringValue\":\"")+status+"\"},";
    json += "\"startAt\":{\"timestampValue\":\""+g_sessionStart+"\"},";
    if(!g_windowsBootIso.empty()) json += "\"bootAt\":{\"timestampValue\":\""+g_windowsBootIso+"\"},";
    json += "\"lastHeartbeatAt\":{\"timestampValue\":\""+heartbeat+"\"},";
    json += "\"durationSeconds\":{\"integerValue\":\""+std::to_string(durationSeconds)+"\"}";
    if(!endAt.empty()) json += ",\"endAt\":{\"timestampValue\":\""+endAt+"\"}";
    json += "}}";
    return json;
}
static bool saveSessionState() {
    std::ofstream out(sessionStateFile(),std::ios::binary|std::ios::trunc);
    if(!out) return false;
    out<<narrow(g_sessionId)<<"\n"<<narrow(g_workLocation)<<"\n"<<g_sessionStart<<"\n"
       <<g_sessionStartTicks<<"\n"<<g_lastHeartbeat<<"\n"<<g_lastHeartbeatTicks<<"\n";
    out.flush(); return out.good();
}
static void clearSessionState() { DeleteFileW(sessionStateFile().c_str()); }
static bool updateSession(const char* status, const std::string& heartbeat, const std::string& endAt, ULONGLONG durationSeconds, const wchar_t* method) {
    if(g_sessionId.empty()) return false;
    return writeDocument(L"desktop_monitoring_sessions",g_sessionId,sessionJson(status,heartbeat,endAt,durationSeconds),method);
}
static void recoverPreviousSession() {
    std::ifstream in(sessionStateFile(),std::ios::binary);
    if(!in) return;
    std::string id,location,start,heartbeat; std::string startTicksText,heartbeatTicksText;
    std::getline(in,id); std::getline(in,location); std::getline(in,start);
    std::getline(in,startTicksText); std::getline(in,heartbeat); std::getline(in,heartbeatTicksText);
    if(id.empty() || start.empty() || heartbeat.empty()) { clearSessionState(); return; }
    try {
        g_sessionId=widen(id); g_workLocation=widen(location); g_sessionStart=start;
        g_sessionStartTicks=std::stoull(startTicksText); g_lastHeartbeat=heartbeat;
        g_lastHeartbeatTicks=std::stoull(heartbeatTicksText);
    } catch(...) { clearSessionState(); return; }
    ULONGLONG duration=g_lastHeartbeatTicks>g_sessionStartTicks ? (g_lastHeartbeatTicks-g_sessionStartTicks)/10000000ULL : 0;
    if(!updateSession("interrupted",g_lastHeartbeat,g_lastHeartbeat,duration,L"PATCH")) return;
    clearSessionState();
    g_sessionId.clear(); g_workLocation.clear(); g_sessionStart.clear();
    g_sessionStartTicks=0; g_lastHeartbeatTicks=0; g_lastHeartbeat.clear();
}
static void closeSession(const char* reason) {
    if(g_sessionId.empty()) return;
    ULONGLONG now=currentFileTimeTicks();
    std::string ended=isoNow();
    ULONGLONG duration=now>g_sessionStartTicks ? (now-g_sessionStartTicks)/10000000ULL : 0;
    if(updateSession(reason,ended,ended,duration,L"PATCH")) clearSessionState();
    else {
        g_lastHeartbeat=ended; g_lastHeartbeatTicks=now; saveSessionState();
    }
    g_monitoring=false; KillTimer(g_window,SAMPLE_TIMER);
    g_sessionId.clear(); g_workLocation.clear(); g_sessionStart.clear();
    g_sessionStartTicks=0; g_lastHeartbeatTicks=0; g_lastHeartbeat.clear();
}
static void addTrayIcon() {
    if(g_trayAdded || !g_window) return;
    NOTIFYICONDATAW data{}; data.cbSize=sizeof(data); data.hWnd=g_window; data.uID=TRAY_ICON_ID;
    data.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP; data.uCallbackMessage=WM_EXFIN_TRAY;
    data.hIcon=LoadIconW(nullptr,IDI_APPLICATION);
    wcscpy_s(data.szTip,L"EXFIN OMS — Monitoring active");
    g_trayAdded=Shell_NotifyIconW(NIM_ADD,&data)!=FALSE;
    if(g_trayAdded){ data.uVersion=NOTIFYICON_VERSION_4; Shell_NotifyIconW(NIM_SETVERSION,&data); }
}
static void removeTrayIcon() {
    if(!g_trayAdded || !g_window) return;
    NOTIFYICONDATAW data{}; data.cbSize=sizeof(data); data.hWnd=g_window; data.uID=TRAY_ICON_ID;
    Shell_NotifyIconW(NIM_DELETE,&data); g_trayAdded=false;
}
static void showWorkLocationPrompt() {
    if(!g_approved || !consentAccepted() || g_monitoring || !g_sessionId.empty() || g_locationPromptShown) return;
    g_locationPromptShown=true;
    // The window may have been hidden by the Close window button while the
    // approval timer continued running. Restore the parent before showing
    // child location controls so the required choice is always visible.
    ShowWindow(g_window, SW_RESTORE);
    ShowWindow(g_window, SW_SHOW);
    ShowWindow(g_name,SW_HIDE); ShowWindow(g_mobile,SW_HIDE); ShowWindow(g_notice,SW_HIDE); ShowWindow(g_register,SW_HIDE);
    ShowWindow(g_locationTitle,SW_SHOW); ShowWindow(g_office,SW_SHOW); ShowWindow(g_wfh,SW_SHOW); ShowWindow(g_startSession,SW_SHOW);
    SendMessageW(g_office, BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(g_wfh, BM_SETCHECK, BST_UNCHECKED, 0);
    std::wstring title=L"EXFIN OMS Windows Monitor";
    if(!g_employeeName.empty()) title+=L" — "+g_employeeName;
    SetWindowTextW(g_window,title.c_str());
    SetWindowTextW(g_locationTitle,(L"Welcome "+g_employeeName+L". Select work location for this session:").c_str());
    setStatus(L"Select Office or Work From Home, then confirm to start monitoring.");
    BringWindowToTop(g_window);
    SetForegroundWindow(g_window);
}
static void startMonitoring(const std::wstring& location) {
    if (!g_approved || g_uid.empty() || g_idToken.empty()) { setStatus(L"Waiting for Admin approval. Monitoring has not started."); return; }
    if (!consentAccepted()) { setStatus(L"Please acknowledge the monitoring notice first."); return; }
    g_workLocation=location; g_sessionId=randomId();
    g_sessionStartTicks=g_approvalKnownAtStartup && g_windowsBootTicks ? g_windowsBootTicks : currentFileTimeTicks();
    g_sessionStart=g_approvalKnownAtStartup && !g_windowsBootIso.empty() ? g_windowsBootIso : isoNow();
    g_lastHeartbeat=isoNow(); g_lastHeartbeatTicks=currentFileTimeTicks();
    ULONGLONG duration=0;
    if(!writeDocument(L"desktop_monitoring_sessions",g_sessionId,sessionJson("active",g_lastHeartbeat,"",duration),L"POST")) {
        g_sessionId.clear(); setStatus(L"Could not start the session because it could not be saved. Please retry when connected."); return;
    }
    saveSessionState();
    g_monitoring=true; registerStartup();
    ShowWindow(g_locationTitle,SW_HIDE); ShowWindow(g_office,SW_HIDE); ShowWindow(g_wfh,SW_HIDE); ShowWindow(g_startSession,SW_HIDE);
    setStatus(location==L"office" ? L"Office session started. Full time until shutdown will be counted." : L"Work From Home session started. Full time until shutdown will be counted.");
    sampleAndUpload(); SetTimer(g_window,SAMPLE_TIMER,SAMPLE_INTERVAL_MS,nullptr);
    addTrayIcon();
    ShowWindow(g_window,SW_HIDE);
}
static void createControls(HWND w) {
    HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    auto label = [&](const wchar_t* t,int x,int y,int width,int height=22){ HWND h=CreateWindowW(L"STATIC",t,WS_CHILD|WS_VISIBLE,x,y,width,height,w,nullptr,nullptr,nullptr); SendMessageW(h,WM_SETFONT,(WPARAM)font,TRUE); return h; };
    label(L"EXFIN OMS — Windows Activity Monitor",24,18,560,28);
    label(L"Company computer registration — no employee sign-in or password required",24,55,620);
    label(L"Employee name",24,90,260); g_name=CreateWindowW(L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_BORDER|ES_AUTOHSCROLL,24,112,420,27,w,(HMENU)101,nullptr,nullptr);
    label(L"Mobile number",24,148,260); g_mobile=CreateWindowW(L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_BORDER|ES_AUTOHSCROLL,24,170,260,27,w,(HMENU)102,nullptr,nullptr);
    g_notice=CreateWindowW(L"BUTTON",L"I have read the company computer monitoring notice.",WS_CHILD|WS_VISIBLE|BS_AUTOCHECKBOX,24,210,560,26,w,(HMENU)103,nullptr,nullptr);
    label(L"Collected: active/idle state, timestamps and foreground application name.",24,248,650,22);
    label(L"Not collected: screenshots, keystrokes, passwords, clipboard, page contents or window titles.",24,270,670,22);
    label(L"Idle after 5 minutes. Activity status is reported every 60 seconds.",24,292,620,22);
    g_register=CreateWindowW(L"BUTTON",L"Register computer",WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,24,330,160,32,w,(HMENU)104,nullptr,nullptr);
    HWND exitButton=CreateWindowW(L"BUTTON",L"Minimize to tray",WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON,198,330,150,32,w,(HMENU)107,nullptr,nullptr); SendMessageW(exitButton,WM_SETFONT,(WPARAM)font,TRUE);
    g_locationTitle=label(L"Select work location for this session:",24,330,500,24);
    g_office=CreateWindowW(L"BUTTON",L"Office",WS_CHILD|BS_AUTORADIOBUTTON,24,360,120,26,w,(HMENU)108,nullptr,nullptr);
    g_wfh=CreateWindowW(L"BUTTON",L"Work From Home",WS_CHILD|BS_AUTORADIOBUTTON,160,360,190,26,w,(HMENU)109,nullptr,nullptr);
    g_startSession=CreateWindowW(L"BUTTON",L"Confirm and Start Monitoring",WS_CHILD|BS_DEFPUSHBUTTON,24,395,230,32,w,(HMENU)110,nullptr,nullptr);
    ShowWindow(g_locationTitle,SW_HIDE); ShowWindow(g_office,SW_HIDE); ShowWindow(g_wfh,SW_HIDE); ShowWindow(g_startSession,SW_HIDE);
    g_status=label(L"Not registered. Enter your name and mobile number.",24,445,660,36);
    for(HWND h : {g_name,g_mobile,g_notice,g_register}) SendMessageW(h,WM_SETFONT,(WPARAM)font,TRUE);
}
static LRESULT CALLBACK wndProc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_CREATE) { g_window=w; createControls(w); return 0; }
    if (m == WM_COMMAND) {
        switch (LOWORD(wp)) {
        case 104: {
            wchar_t name[256]{}, mobile[64]{};
            GetWindowTextW(g_name,name,256); GetWindowTextW(g_mobile,mobile,64);
            std::wstring cleanMobile;
            for(wchar_t ch:std::wstring(mobile)) if(iswdigit(ch)) cleanMobile+=ch;
            if(wcslen(name)<2 || cleanMobile.size()<10 || cleanMobile.size()>15) {
                setStatus(L"Enter your full name and a valid mobile number."); return 0;
            }
            if(SendMessageW(g_notice,BM_GETCHECK,0,0)!=BST_CHECKED) {
                setStatus(L"Please read and acknowledge the monitoring notice."); return 0;
            }
            setStatus(L"Submitting registration securely...");
            if(submitRegistration(name,cleanMobile)) {
                saveConsent(); registerStartup();
                ShowWindow(g_name,SW_HIDE); ShowWindow(g_mobile,SW_HIDE); ShowWindow(g_register,SW_HIDE);
                setStatus(L"Registration submitted. Waiting for Admin approval...");
                SetTimer(w,APPROVAL_TIMER,30000,nullptr);
                checkApproval();
            } else setStatus(L"Registration could not be submitted. Check internet access and try again.");
            return 0;
        }
        case 110: {
            bool office=SendMessageW(g_office,BM_GETCHECK,0,0)==BST_CHECKED;
            bool wfh=SendMessageW(g_wfh,BM_GETCHECK,0,0)==BST_CHECKED;
            if(!office && !wfh){setStatus(L"Please select Office or Work From Home.");return 0;}
            const wchar_t* place=office?L"office":L"work_from_home";
            const wchar_t* label=office?L"Office":L"Work From Home";
            std::wstring prompt=L"You selected: "; prompt+=label;
            prompt+=L". Monitoring will start now and the full session will be counted until Windows shuts down. Continue?";
            if(MessageBoxW(w,prompt.c_str(),L"Confirm work location",MB_ICONQUESTION|MB_YESNO|MB_DEFBUTTON2)==IDYES) startMonitoring(place);
            return 0;
        }
        case 107: ShowWindow(w,SW_HIDE); return 0;
        }
    }
    if (m == WM_EXFIN_TRAY) {
        if(LOWORD(lp)==WM_LBUTTONDBLCLK || LOWORD(lp)==NIN_SELECT) { ShowWindow(w,SW_RESTORE); SetForegroundWindow(w); }
        return 0;
    }
    if (m == WM_TIMER && wp == SAMPLE_TIMER) { sampleAndUpload(); return 0; }
    if (m == WM_TIMER && wp == APPROVAL_TIMER) { checkApproval(); return 0; }
    if (m == WM_QUERYENDSESSION) return TRUE;
    if (m == WM_ENDSESSION && wp) { closeSession("completed"); return 0; }
    if (m == WM_CLOSE) { ShowWindow(w,SW_HIDE); return 0; }
    if (m == WM_DESTROY) { removeTrayIcon(); KillTimer(w,SAMPLE_TIMER); KillTimer(w,APPROVAL_TIMER); PostQuitMessage(0); return 0; }
    return DefWindowProcW(w,m,wp,lp);
}
static bool launchFromManagedInstallFolder() {
    // Keep the program in a user-writable location so future updates need no installer or elevation. Windows v0.2.6 release trigger.
    wchar_t current[MAX_PATH]{};
    DWORD length=GetModuleFileNameW(nullptr,current,MAX_PATH);
    if(!length || length>=MAX_PATH) return false;
    std::wstring managed=appFolder()+L"\\EXFINOMS.exe";
    if(_wcsicmp(current,managed.c_str())==0) return false;
    if(!CopyFileW(current,managed.c_str(),FALSE)) {
        // If a managed copy already exists (for example, it is currently running),
        // prefer that copy; it can safely update itself after its next startup.
        if(GetFileAttributesW(managed.c_str())==INVALID_FILE_ATTRIBUTES) {
            MessageBoxW(nullptr,L"EXFIN OMS could not prepare its automatic-update folder. Please check write access to your Windows user profile.",L"EXFIN OMS Windows Monitor",MB_ICONWARNING|MB_OK);
            return false;
        }
    }
    std::wstring command=L"\""+managed+L"\"";
    STARTUPINFOW si{}; si.cb=sizeof(si); PROCESS_INFORMATION pi{};
    std::wstring workingDirectory=appFolder();
    if(!CreateProcessW(managed.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,workingDirectory.c_str(),&si,&pi)) {
        MessageBoxW(nullptr,L"EXFIN OMS copied its program file but could not start the managed copy. Please run it again.",L"EXFIN OMS Windows Monitor",MB_ICONWARNING|MB_OK);
        return false;
    }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return true;
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE, PWSTR,int show) {
    if(launchFromManagedInstallFolder()) return 0;
    // Prevent Windows startup and a manual launch from running two agents
    // for the same interactive Windows session and creating duplicate work sessions.
    HANDLE instanceMutex = CreateMutexW(nullptr, TRUE, L"Local\\EXFINOMSDesktopAgent");
    if (!instanceMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (instanceMutex) CloseHandle(instanceMutex);
        return 0;
    }
    g_dataDir=appFolder(); g_uid=loadUid(); g_refreshToken=loadRefreshToken();
    ULONGLONG nowTicks=currentFileTimeTicks();
    g_windowsBootTicks=nowTicks-static_cast<ULONGLONG>(GetTickCount64())*10000ULL;
    g_windowsBootIso=isoFromFileTimeTicks(g_windowsBootTicks);
    WNDCLASSW wc{}; wc.lpfnWndProc=wndProc; wc.hInstance=instance; wc.lpszClassName=L"EXFINOMSDesktopAgent"; wc.hCursor=LoadCursor(nullptr,IDC_ARROW); wc.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);
    RegisterClassW(&wc);
    HWND w=CreateWindowW(wc.lpszClassName,L"EXFIN OMS Windows Monitor",WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX, CW_USEDEFAULT,CW_USEDEFAULT,720,470,nullptr,nullptr,instance,nullptr);
    if (!w) return 1;
    ShowWindow(w,SW_SHOW); UpdateWindow(w);
    registerStartup(); // Show the registration/monitoring window at each Windows user sign-in.
    checkForAgentUpdate();
    if(consentAccepted()) SendMessageW(g_notice,BM_SETCHECK,BST_CHECKED,0);
    if(!g_uid.empty() && !g_refreshToken.empty() && refreshIdToken()) {
        g_approvalKnownAtStartup=g_approved;
        checkApproval();
    } else if(!g_uid.empty()) {
        setStatus(L"Connecting to the approved computer registration. Retrying automatically...");
    }
    // Approval polling is armed before the first check so an approved device
    // can cancel it without a later startup call accidentally re-arming it.
    if(g_uid.empty() || g_refreshToken.empty()) SetTimer(w,APPROVAL_TIMER,15000,nullptr);
    MSG msg{}; while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
    return 0;
}
