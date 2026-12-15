#pragma once
// ============================================================================
//  supabase_client.h — Lightweight WinHTTP + JSON Supabase Auth & Cookie Sync
//  Exception-free (/GR- /D_HAS_EXCEPTIONS=0) C++20 for Vincenzo (QuickSearch).
// ============================================================================

#include <Windows.h>
#include <winhttp.h>
#include <shlwapi.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>
#include <map>
#include <mutex>
#include <array>

#if __has_include("supabase_secrets.h")
#include "supabase_secrets.h"
#endif
#ifndef VINCENZO_SUPABASE_URL
#define VINCENZO_SUPABASE_URL ""
#endif
#ifndef VINCENZO_SUPABASE_ANON_KEY
#define VINCENZO_SUPABASE_ANON_KEY ""
#endif

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")

namespace sb {

// Compile-time XOR string obfuscator so embedded credentials are not stored
// as plaintext strings in the compiled binary (.rdata).
template <size_t N, uint8_t Key>
struct ObfStr {
  std::array<uint8_t, N> data{};
  constexpr ObfStr(const char (&str)[N]) {
    for (size_t i = 0; i < N; ++i) {
      data[i] = (uint8_t)str[i] ^ (uint8_t)(Key + (uint8_t)(i * 31));
    }
  }
  std::string Decode() const {
    if (N <= 1) return "";
    std::string out(N - 1, '\0');
    for (size_t i = 0; i < N - 1; ++i) {
      out[i] = (char)(data[i] ^ (uint8_t)(Key + (uint8_t)(i * 31)));
    }
    return out;
  }
};

// ------------------------------------------------------------------ AES-256-GCM Cookie Encryption
namespace crypto {

inline std::string Base64Encode(const uint8_t* data, size_t len) {
  if (!data || len == 0) return "";
  DWORD outLen = 0;
  if (!CryptBinaryToStringA(data, (DWORD)len, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &outLen))
    return "";
  std::string out(outLen, '\0');
  if (!CryptBinaryToStringA(data, (DWORD)len, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, &out[0], &outLen))
    return "";
  while (!out.empty() && out.back() == '\0') out.pop_back();
  return out;
}

inline bool Base64Decode(const std::string& b64, std::vector<uint8_t>& out) {
  if (b64.empty()) { out.clear(); return true; }
  DWORD outLen = 0;
  if (!CryptStringToBinaryA(b64.c_str(), (DWORD)b64.size(), CRYPT_STRING_BASE64, nullptr, &outLen, nullptr, nullptr))
    return false;
  out.resize(outLen);
  return CryptStringToBinaryA(b64.c_str(), (DWORD)b64.size(), CRYPT_STRING_BASE64, out.data(), &outLen, nullptr, nullptr) != FALSE;
}

inline bool DeriveUserKey(const std::string& userId, uint8_t keyOut[32]) {
  BCRYPT_ALG_HANDLE hAlg = nullptr;
  BCRYPT_HASH_HANDLE hHash = nullptr;
  if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
    return false;
  bool ok = false;
  if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) == 0) {
    std::string material = "vincenzo:cookie-key:v1:" + userId;
    if (BCryptHashData(hHash, (PUCHAR)material.data(), (ULONG)material.size(), 0) == 0 &&
        BCryptFinishHash(hHash, keyOut, 32, 0) == 0) {
      ok = true;
    }
    BCryptDestroyHash(hHash);
  }
  BCryptCloseAlgorithmProvider(hAlg, 0);
  return ok;
}

inline bool DeriveVaultKeyPBKDF2(const std::string& masterPass, const uint8_t* salt, size_t saltLen, uint8_t keyOut[32]) {
  if (masterPass.empty() || !salt || saltLen == 0) return false;
  BCRYPT_ALG_HANDLE hAlg = nullptr;
  if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0)
    return false;
  NTSTATUS st = BCryptDeriveKeyPBKDF2(
      hAlg,
      (PUCHAR)masterPass.data(), (ULONG)masterPass.size(),
      (PUCHAR)salt, (ULONG)saltLen,
      100000, keyOut, 32, 0);
  BCryptCloseAlgorithmProvider(hAlg, 0);
  return st == 0;
}

inline bool EncryptWithKey(const uint8_t key[32], const std::string& plain, std::string& outEnc) {
  uint8_t nonce[12] = {};
  if (BCryptGenRandom(nullptr, nonce, sizeof(nonce), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    return false;

  BCRYPT_ALG_HANDLE hAlg = nullptr;
  BCRYPT_KEY_HANDLE hKey = nullptr;
  if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0)
    return false;

  bool ok = false;
  if (BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM,
                        sizeof(BCRYPT_CHAIN_MODE_GCM), 0) == 0 &&
      BCryptGenerateSymmetricKey(hAlg, &hKey, nullptr, 0, (PUCHAR)key, 32, 0) == 0) {
    uint8_t tag[16] = {};
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = nonce;
    authInfo.cbNonce = sizeof(nonce);
    authInfo.pbTag = tag;
    authInfo.cbTag = sizeof(tag);

    std::vector<uint8_t> cipher(plain.size());
    ULONG cbResult = 0;
    if (BCryptEncrypt(hKey, (PUCHAR)plain.data(), (ULONG)plain.size(), &authInfo,
                      nullptr, 0, cipher.empty() ? nullptr : cipher.data(),
                      (ULONG)cipher.size(), &cbResult, 0) == 0) {
      std::vector<uint8_t> blob;
      blob.reserve(12 + 16 + cbResult);
      blob.insert(blob.end(), nonce, nonce + 12);
      blob.insert(blob.end(), tag, tag + 16);
      blob.insert(blob.end(), cipher.begin(), cipher.begin() + cbResult);
      outEnc = "enc:v1:" + Base64Encode(blob.data(), blob.size());
      ok = true;
    }
    BCryptDestroyKey(hKey);
  }
  BCryptCloseAlgorithmProvider(hAlg, 0);
  return ok;
}

inline bool DecryptWithKey(const uint8_t key[32], const std::string& stored, std::string& outPlain) {
  if (stored.rfind("enc:v1:", 0) != 0) return false;
  std::vector<uint8_t> blob;
  if (!Base64Decode(stored.substr(7), blob) || blob.size() < 28)
    return false;

  const uint8_t* nonce = blob.data();
  const uint8_t* tag = blob.data() + 12;
  const uint8_t* cipher = blob.data() + 28;
  ULONG cipherLen = (ULONG)(blob.size() - 28);

  BCRYPT_ALG_HANDLE hAlg = nullptr;
  BCRYPT_KEY_HANDLE hKey = nullptr;
  if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0)
    return false;

  bool ok = false;
  if (BCryptSetProperty(hAlg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM,
                        sizeof(BCRYPT_CHAIN_MODE_GCM), 0) == 0 &&
      BCryptGenerateSymmetricKey(hAlg, &hKey, nullptr, 0, (PUCHAR)key, 32, 0) == 0) {
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = (PUCHAR)nonce;
    authInfo.cbNonce = 12;
    authInfo.pbTag = (PUCHAR)tag;
    authInfo.cbTag = 16;

    std::string plain(cipherLen, '\0');
    ULONG cbResult = 0;
    if (BCryptDecrypt(hKey, (PUCHAR)cipher, cipherLen, &authInfo,
                      nullptr, 0, cipherLen ? (PUCHAR)&plain[0] : nullptr,
                      cipherLen, &cbResult, 0) == 0) {
      plain.resize(cbResult);
      outPlain = std::move(plain);
      ok = true;
    }
    BCryptDestroyKey(hKey);
  }
  BCryptCloseAlgorithmProvider(hAlg, 0);
  return ok;
}

inline bool EncryptCookies(const std::string& userId, const std::string& plain, std::string& outEnc) {
  uint8_t key[32] = {};
  if (!DeriveUserKey(userId, key)) return false;
  bool ok = EncryptWithKey(key, plain, outEnc);
  SecureZeroMemory(key, sizeof(key));
  return ok;
}

inline bool DecryptCookies(const std::string& userId, const std::string& stored, std::string& outPlain) {
  if (stored.rfind("enc:v1:", 0) != 0) {
    outPlain = stored;
    return true;
  }
  uint8_t key[32] = {};
  if (!DeriveUserKey(userId, key)) return false;
  bool ok = DecryptWithKey(key, stored, outPlain);
  SecureZeroMemory(key, sizeof(key));
  return ok;
}

} // namespace crypto

// ------------------------------------------------------------------ JSON helper
namespace json {

inline std::string Escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 16);
  for (unsigned char c : s) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          snprintf(buf, sizeof(buf), "\\u%04x", (unsigned int)c);
          out += buf;
        } else {
          out += (char)c;
        }
        break;
    }
  }
  return out;
}

struct Value {
  enum Type { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };
  Type type = J_NULL;
  bool boolVal = false;
  double numVal = 0.0;
  int64_t intVal = 0;
  std::string strVal;
  std::vector<Value> arrVal;
  std::map<std::string, Value> objVal;

  const Value* Get(const std::string& key) const {
    if (type != J_OBJ) return nullptr;
    auto it = objVal.find(key);
    return (it == objVal.end()) ? nullptr : &it->second;
  }

  std::string GetStr(const std::string& key, const std::string& def = "") const {
    const Value* v = Get(key);
    return (v && v->type == J_STR) ? v->strVal : def;
  }

  int64_t GetInt(const std::string& key, int64_t def = 0) const {
    const Value* v = Get(key);
    return (v && v->type == J_NUM) ? v->intVal : def;
  }

  bool GetBool(const std::string& key, bool def = false) const {
    const Value* v = Get(key);
    return (v && v->type == J_BOOL) ? v->boolVal : def;
  }
};

struct Parser {
  const char* p = nullptr;
  const char* end = nullptr;

  void SkipWs() {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
  }

  bool ParseString(std::string& out) {
    if (p >= end || *p != '"') return false;
    ++p;
    out.clear();
    while (p < end) {
      char c = *p++;
      if (c == '"') return true;
      if (c == '\\') {
        if (p >= end) return false;
        char e = *p++;
        switch (e) {
          case '"':  out += '"'; break;
          case '\\': out += '\\'; break;
          case '/':  out += '/'; break;
          case 'b':  out += '\b'; break;
          case 'f':  out += '\f'; break;
          case 'n':  out += '\n'; break;
          case 'r':  out += '\r'; break;
          case 't':  out += '\t'; break;
          case 'u': {
            if (p + 4 > end) return false;
            unsigned int cp = 0;
            for (int i = 0; i < 4; ++i) {
              char h = p[i];
              cp <<= 4;
              if (h >= '0' && h <= '9') cp |= (unsigned int)(h - '0');
              else if (h >= 'a' && h <= 'f') cp |= (unsigned int)(h - 'a' + 10);
              else if (h >= 'A' && h <= 'F') cp |= (unsigned int)(h - 'A' + 10);
              else return false;
            }
            p += 4;
            if (cp < 0x80) {
              out += (char)cp;
            } else if (cp < 0x800) {
              out += (char)(0xC0 | (cp >> 6));
              out += (char)(0x80 | (cp & 0x3F));
            } else {
              out += (char)(0xE0 | (cp >> 12));
              out += (char)(0x80 | ((cp >> 6) & 0x3F));
              out += (char)(0x80 | (cp & 0x3F));
            }
            break;
          }
          default: out += e; break;
        }
      } else {
        out += c;
      }
    }
    return false;
  }

  bool ParseValue(Value& out, int depth = 0) {
    if (depth > 64) return false;
    SkipWs();
    if (p >= end) return false;
    char c = *p;
    if (c == '"') {
      out.type = Value::J_STR;
      return ParseString(out.strVal);
    }
    if (c == '{') {
      out.type = Value::J_OBJ;
      ++p;
      SkipWs();
      if (p < end && *p == '}') { ++p; return true; }
      while (p < end) {
        SkipWs();
        std::string key;
        if (!ParseString(key)) return false;
        SkipWs();
        if (p >= end || *p != ':') return false;
        ++p;
        Value val;
        if (!ParseValue(val, depth + 1)) return false;
        out.objVal.emplace(std::move(key), std::move(val));
        SkipWs();
        if (p < end && *p == ',') { ++p; continue; }
        if (p < end && *p == '}') { ++p; return true; }
        return false;
      }
      return false;
    }
    if (c == '[') {
      out.type = Value::J_ARR;
      ++p;
      SkipWs();
      if (p < end && *p == ']') { ++p; return true; }
      while (p < end) {
        Value elem;
        if (!ParseValue(elem, depth + 1)) return false;
        out.arrVal.push_back(std::move(elem));
        SkipWs();
        if (p < end && *p == ',') { ++p; continue; }
        if (p < end && *p == ']') { ++p; return true; }
        return false;
      }
      return false;
    }
    if (c == 't' && end - p >= 4 && memcmp(p, "true", 4) == 0) {
      out.type = Value::J_BOOL;
      out.boolVal = true;
      p += 4;
      return true;
    }
    if (c == 'f' && end - p >= 5 && memcmp(p, "false", 5) == 0) {
      out.type = Value::J_BOOL;
      out.boolVal = false;
      p += 5;
      return true;
    }
    if (c == 'n' && end - p >= 4 && memcmp(p, "null", 4) == 0) {
      out.type = Value::J_NULL;
      p += 4;
      return true;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      const char* start = p;
      if (*p == '-') ++p;
      while (p < end && *p >= '0' && *p <= '9') ++p;
      if (p < end && *p == '.') {
        ++p;
        while (p < end && *p >= '0' && *p <= '9') ++p;
      }
      if (p < end && (*p == 'e' || *p == 'E')) {
        ++p;
        if (p < end && (*p == '+' || *p == '-')) ++p;
        while (p < end && *p >= '0' && *p <= '9') ++p;
      }
      std::string numStr(start, p);
      out.type = Value::J_NUM;
      out.numVal = strtod(numStr.c_str(), nullptr);
      out.intVal = _strtoi64(numStr.c_str(), nullptr, 10);
      return true;
    }
    return false;
  }
};

inline bool Parse(const std::string& input, Value& out) {
  Parser parser;
  parser.p = input.data();
  parser.end = input.data() + input.size();
  return parser.ParseValue(out);
}

} // namespace json

// ------------------------------------------------------------------ UTF helper
inline std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return L"";
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
  if (n <= 0) return L"";
  std::wstring w((size_t)n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
  return w;
}

inline std::string WideToUtf8(const std::wstring& w) {
  if (w.empty()) return "";
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return "";
  std::string s((size_t)n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

inline std::string ReadFileStr(const std::string& path) {
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) return "";
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (sz <= 0 || sz > 32 * 1024 * 1024) { fclose(f); return ""; }
  std::string buf((size_t)sz, '\0');
  size_t rd = fread(&buf[0], 1, (size_t)sz, f);
  fclose(f);
  buf.resize(rd);
  return buf;
}

inline bool WriteFileStr(const std::string& path, const std::string& content) {
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) return false;
  size_t wr = fwrite(content.data(), 1, content.size(), f);
  fclose(f);
  return wr == content.size();
}

// ------------------------------------------------------------------ Config & Session
struct Config {
  std::string supabaseUrl;      // e.g. https://xxxx.supabase.co
  std::string supabaseAnonKey;  // e.g. eyJhbGciOi...

  bool IsValid() const {
    return !supabaseUrl.empty() && !supabaseAnonKey.empty() &&
           supabaseUrl.rfind("http", 0) == 0;
  }
};

struct Session {
  std::string accessToken;
  std::string refreshToken;
  std::string userId;
  std::string email;

  bool IsSignedIn() const {
    return !accessToken.empty() && !userId.empty();
  }
  void Clear() {
    accessToken.clear();
    refreshToken.clear();
    userId.clear();
    email.clear();
  }
};

struct HttpResponse {
  int status = 0;
  std::string body;
  std::string error;
};

inline std::string ExeDirPath() {
  char path[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, path, MAX_PATH);
  PathRemoveFileSpecA(path);
  return std::string(path);
}

inline std::string TrimUrl(const std::string& u) {
  std::string s = u;
  while (!s.empty() && (s.back() == '/' || s.back() == ' ' || s.back() == '\r' || s.back() == '\n'))
    s.pop_back();
  size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
  return s.substr(i);
}

inline Config LoadConfig(const std::string& dataDir) {
  Config cfg;
  // 1. Check %LOCALAPPDATA%\QuickSearch\supabase_config.json
  // 2. Fallback to <exe_dir>\supabase_config.json
  std::vector<std::string> candidates = {
    dataDir + "\\supabase_config.json",
    ExeDirPath() + "\\supabase_config.json"
  };
  for (const auto& p : candidates) {
    std::string raw = ReadFileStr(p);
    if (raw.empty()) continue;
    json::Value root;
    if (json::Parse(raw, root)) {
      std::string url = TrimUrl(root.GetStr("supabase_url"));
      std::string key = TrimUrl(root.GetStr("supabase_anon_key"));
      if (!url.empty() && !key.empty()) {
        cfg.supabaseUrl = url;
        cfg.supabaseAnonKey = key;
        return cfg;
      }
    }
  }
  // 3. Fallback to environment variables
  char envUrl[512] = {}, envKey[1024] = {};
  if (GetEnvironmentVariableA("SUPABASE_URL", envUrl, sizeof(envUrl)) > 0 &&
      GetEnvironmentVariableA("SUPABASE_ANON_KEY", envKey, sizeof(envKey)) > 0) {
    cfg.supabaseUrl = TrimUrl(envUrl);
    cfg.supabaseAnonKey = TrimUrl(envKey);
    if (cfg.IsValid()) return cfg;
  }
  // 4. Embedded compile-time obfuscated credentials (for published builds)
  static constexpr ObfStr<sizeof(VINCENZO_SUPABASE_URL), 0x5A> kObfUrl(VINCENZO_SUPABASE_URL);
  static constexpr ObfStr<sizeof(VINCENZO_SUPABASE_ANON_KEY), 0xA7> kObfKey(VINCENZO_SUPABASE_ANON_KEY);
  cfg.supabaseUrl = TrimUrl(kObfUrl.Decode());
  cfg.supabaseAnonKey = TrimUrl(kObfKey.Decode());
  return cfg;
}

inline bool SaveConfig(const std::string& dataDir, const Config& cfg) {
  std::string body = "{\n"
    "  \"supabase_url\": \"" + json::Escape(TrimUrl(cfg.supabaseUrl)) + "\",\n"
    "  \"supabase_anon_key\": \"" + json::Escape(TrimUrl(cfg.supabaseAnonKey)) + "\"\n"
    "}\n";
  return WriteFileStr(dataDir + "\\supabase_config.json", body);
}

inline Session LoadSession(const std::string& dataDir) {
  Session s;
  std::string raw = ReadFileStr(dataDir + "\\supabase_session.json");
  if (raw.empty()) return s;
  json::Value root;
  if (json::Parse(raw, root)) {
    s.accessToken  = root.GetStr("access_token");
    s.refreshToken = root.GetStr("refresh_token");
    s.userId       = root.GetStr("user_id");
    s.email        = root.GetStr("email");
  }
  return s;
}

inline bool SaveSession(const std::string& dataDir, const Session& s) {
  std::string body = "{\n"
    "  \"access_token\": \"" + json::Escape(s.accessToken) + "\",\n"
    "  \"refresh_token\": \"" + json::Escape(s.refreshToken) + "\",\n"
    "  \"user_id\": \"" + json::Escape(s.userId) + "\",\n"
    "  \"email\": \"" + json::Escape(s.email) + "\"\n"
    "}\n";
  return WriteFileStr(dataDir + "\\supabase_session.json", body);
}

inline void DeleteSessionFile(const std::string& dataDir) {
  DeleteFileA((dataDir + "\\supabase_session.json").c_str());
}

// ------------------------------------------------------------------ WinHTTP
inline HttpResponse HttpRequest(
    const std::string& baseUrl,
    const std::string& method,
    const std::string& pathAndQuery,
    const std::string& body,
    const std::vector<std::string>& extraHeaders) {
  HttpResponse res;
  std::wstring wUrl = Utf8ToWide(baseUrl);

  URL_COMPONENTS uc = {};
  uc.dwStructSize = sizeof(uc);
  wchar_t host[256] = {};
  wchar_t urlPath[1024] = {};
  uc.lpszHostName = host;
  uc.dwHostNameLength = 256;
  uc.lpszUrlPath = urlPath;
  uc.dwUrlPathLength = 1024;
  if (!WinHttpCrackUrl(wUrl.c_str(), (DWORD)wUrl.size(), 0, &uc)) {
    res.error = "Invalid Supabase URL";
    return res;
  }

  HINTERNET hSession = WinHttpOpen(L"QuickSearch-Vincenzo/1.0",
                                   WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                   WINHTTP_NO_PROXY_NAME,
                                   WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSession) {
    res.error = "WinHttpOpen failed";
    return res;
  }

  // Reasonable timeouts (connect 8s, send 15s, receive 20s)
  WinHttpSetTimeouts(hSession, 8000, 8000, 15000, 20000);

  HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
  if (!hConnect) {
    WinHttpCloseHandle(hSession);
    res.error = "WinHttpConnect failed";
    return res;
  }

  std::string fullPath = WideToUtf8(urlPath);
  if (!fullPath.empty() && fullPath.back() == '/' && !pathAndQuery.empty() && pathAndQuery.front() == '/')
    fullPath.pop_back();
  fullPath += pathAndQuery;

  std::wstring wMethod = Utf8ToWide(method);
  std::wstring wPath = Utf8ToWide(fullPath);
  DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;

  HINTERNET hRequest = WinHttpOpenRequest(hConnect, wMethod.c_str(), wPath.c_str(),
                                          nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!hRequest) {
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    res.error = "WinHttpOpenRequest failed";
    return res;
  }

  std::wstring headers;
  for (const auto& h : extraHeaders) {
    headers += Utf8ToWide(h) + L"\r\n";
  }

  BOOL sent = WinHttpSendRequest(
      hRequest,
      headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
      headers.empty() ? 0 : (DWORD)-1L,
      body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(),
      (DWORD)body.size(),
      (DWORD)body.size(),
      0);

  if (!sent || !WinHttpReceiveResponse(hRequest, nullptr)) {
    DWORD err = GetLastError();
    char buf[128];
    snprintf(buf, sizeof(buf), "Network request failed (WinHTTP error %lu)", err);
    res.error = buf;
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return res;
  }

  DWORD statusCode = 0;
  DWORD sz = sizeof(statusCode);
  WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &sz, WINHTTP_NO_HEADER_INDEX);
  res.status = (int)statusCode;

  DWORD avail = 0;
  while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
    std::string chunk(avail, '\0');
    DWORD read = 0;
    if (WinHttpReadData(hRequest, &chunk[0], avail, &read) && read > 0) {
      chunk.resize(read);
      res.body += chunk;
    } else {
      break;
    }
  }

  WinHttpCloseHandle(hRequest);
  WinHttpCloseHandle(hConnect);
  WinHttpCloseHandle(hSession);
  return res;
}

// ------------------------------------------------------------------ Client
class Client {
 public:
  void Init(const std::string& dataDir) {
    std::lock_guard<std::mutex> lk(mu_);
    dataDir_ = dataDir;
    cfg_ = LoadConfig(dataDir_);
    sess_ = LoadSession(dataDir_);
  }

  Config GetConfig() {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_;
  }

  void SetConfig(const Config& cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    cfg_ = cfg;
    SaveConfig(dataDir_, cfg_);
  }

  Session GetSession() {
    std::lock_guard<std::mutex> lk(mu_);
    return sess_;
  }

  bool IsConfigured() {
    std::lock_guard<std::mutex> lk(mu_);
    return cfg_.IsValid();
  }

  bool IsSignedIn() {
    std::lock_guard<std::mutex> lk(mu_);
    return sess_.IsSignedIn();
  }

  static std::string ExtractError(const HttpResponse& r) {
    if (!r.error.empty()) return r.error;
    json::Value v;
    if (json::Parse(r.body, v)) {
      std::string msg = v.GetStr("error_description");
      if (msg.empty()) msg = v.GetStr("msg");
      if (msg.empty()) msg = v.GetStr("message");
      if (msg.empty()) msg = v.GetStr("error");
      if (!msg.empty()) return msg;
    }
    char buf[64];
    snprintf(buf, sizeof(buf), "HTTP %d", r.status);
    return std::string(buf) + (r.body.empty() ? "" : (": " + r.body.substr(0, 180)));
  }

  bool SignInWithLoginId(const std::string& loginId, std::string& outErr) {
    std::string payload = "{\"login_id\":\"" + json::Escape(loginId) + "\"}";
    std::vector<std::string> hdrs = { "Content-Type: application/json" };
    HttpResponse r = HttpRequest("https://vincenzo-tool.vercel.app", "POST",
                                 "/api/login-by-id", payload, hdrs);
    if (r.status < 200 || r.status >= 300) {
      outErr = ExtractError(r);
      return false;
    }

    json::Value v;
    if (!json::Parse(r.body, v)) {
      outErr = "Invalid JSON response from login server.";
      return false;
    }

    std::string access = v.GetStr("access_token");
    std::string refresh = v.GetStr("refresh_token");
    std::string uid;
    std::string uemail;
    if (const json::Value* u = v.Get("user")) {
      uid = u->GetStr("id");
      uemail = u->GetStr("email");
    }
    if (access.empty() || uid.empty()) {
      outErr = "Missing access_token or user_id in response.";
      return false;
    }

    {
      std::lock_guard<std::mutex> lk(mu_);
      sess_.accessToken  = access;
      sess_.refreshToken = refresh;
      sess_.userId       = uid;
      sess_.email        = uemail;
      SaveSession(dataDir_, sess_);
    }
    return true;
  }

  bool SendPasswordReset(const std::string& email, std::string& outErr) {
    Config cfg = GetConfig();
    if (!cfg.IsValid()) { outErr = "Supabase URL / Anon Key not configured."; return false; }

    std::string payload = "{\"email\":\"" + json::Escape(email) + "\"}";
    std::vector<std::string> hdrs = {
      "apikey: " + cfg.supabaseAnonKey,
      "Content-Type: application/json"
    };
    HttpResponse r = HttpRequest(cfg.supabaseUrl, "POST", "/auth/v1/recover", payload, hdrs);
    if (r.status < 200 || r.status >= 300) {
      outErr = ExtractError(r);
      return false;
    }
    return true;
  }

  bool SignUp(const std::string& email, const std::string& password,
              std::string& outErr, bool& outNeedsEmailConfirm) {
    outNeedsEmailConfirm = false;
    Config cfg = GetConfig();
    if (!cfg.IsValid()) { outErr = "Supabase URL / Anon Key not configured."; return false; }

    std::string payload = "{\"email\":\"" + json::Escape(email) +
                          "\",\"password\":\"" + json::Escape(password) + "\"}";
    std::vector<std::string> hdrs = {
      "apikey: " + cfg.supabaseAnonKey,
      "Content-Type: application/json"
    };
    HttpResponse r = HttpRequest(cfg.supabaseUrl, "POST", "/auth/v1/signup", payload, hdrs);
    if (r.status < 200 || r.status >= 300) {
      outErr = ExtractError(r);
      return false;
    }

    json::Value v;
    if (!json::Parse(r.body, v)) {
      outErr = "Invalid JSON response from Supabase.";
      return false;
    }

    std::string access = v.GetStr("access_token");
    std::string refresh = v.GetStr("refresh_token");
    std::string uid;
    std::string uemail = email;
    if (const json::Value* u = v.Get("user")) {
      uid = u->GetStr("id");
      if (!u->GetStr("email").empty()) uemail = u->GetStr("email");
    } else {
      uid = v.GetStr("id");
    }

    if (access.empty()) {
      // Supabase has email confirmation enabled; user created but no session yet
      outNeedsEmailConfirm = true;
      return true;
    }

    {
      std::lock_guard<std::mutex> lk(mu_);
      sess_.accessToken = access;
      sess_.refreshToken = refresh;
      sess_.userId = uid;
      sess_.email = uemail;
      SaveSession(dataDir_, sess_);
    }
    return true;
  }

  bool SignIn(const std::string& email, const std::string& password, std::string& outErr) {
    Config cfg = GetConfig();
    if (!cfg.IsValid()) { outErr = "Supabase URL / Anon Key not configured."; return false; }

    std::string payload = "{\"email\":\"" + json::Escape(email) +
                          "\",\"password\":\"" + json::Escape(password) + "\"}";
    std::vector<std::string> hdrs = {
      "apikey: " + cfg.supabaseAnonKey,
      "Content-Type: application/json"
    };
    HttpResponse r = HttpRequest(cfg.supabaseUrl, "POST",
                                 "/auth/v1/token?grant_type=password", payload, hdrs);
    if (r.status < 200 || r.status >= 300) {
      outErr = ExtractError(r);
      return false;
    }

    json::Value v;
    if (!json::Parse(r.body, v)) {
      outErr = "Invalid JSON response from Supabase.";
      return false;
    }

    std::string access = v.GetStr("access_token");
    std::string refresh = v.GetStr("refresh_token");
    std::string uid;
    std::string uemail = email;
    if (const json::Value* u = v.Get("user")) {
      uid = u->GetStr("id");
      if (!u->GetStr("email").empty()) uemail = u->GetStr("email");
    }
    if (access.empty() || uid.empty()) {
      outErr = "Missing access_token or user_id in response.";
      return false;
    }

    {
      std::lock_guard<std::mutex> lk(mu_);
      sess_.accessToken = access;
      sess_.refreshToken = refresh;
      sess_.userId = uid;
      sess_.email = uemail;
      SaveSession(dataDir_, sess_);
    }
    return true;
  }

  bool RefreshSession(std::string& outErr) {
    Config cfg = GetConfig();
    Session sess = GetSession();
    if (!cfg.IsValid() || sess.refreshToken.empty()) {
      outErr = "No refresh token available.";
      return false;
    }

    std::string payload = "{\"refresh_token\":\"" + json::Escape(sess.refreshToken) + "\"}";
    std::vector<std::string> hdrs = {
      "apikey: " + cfg.supabaseAnonKey,
      "Content-Type: application/json"
    };
    HttpResponse r = HttpRequest(cfg.supabaseUrl, "POST",
                                 "/auth/v1/token?grant_type=refresh_token", payload, hdrs);
    if (r.status < 200 || r.status >= 300) {
      outErr = ExtractError(r);
      return false;
    }

    json::Value v;
    if (!json::Parse(r.body, v)) {
      outErr = "Invalid JSON response.";
      return false;
    }
    std::string access = v.GetStr("access_token");
    std::string refresh = v.GetStr("refresh_token");
    if (access.empty()) {
      outErr = "Missing access_token.";
      return false;
    }

    {
      std::lock_guard<std::mutex> lk(mu_);
      sess_.accessToken = access;
      if (!refresh.empty()) sess_.refreshToken = refresh;
      if (const json::Value* u = v.Get("user")) {
        if (!u->GetStr("id").empty()) sess_.userId = u->GetStr("id");
        if (!u->GetStr("email").empty()) sess_.email = u->GetStr("email");
      }
      SaveSession(dataDir_, sess_);
    }
    return true;
  }

  void SignOut() {
    Config cfg = GetConfig();
    Session sess = GetSession();
    if (cfg.IsValid() && !sess.accessToken.empty()) {
      std::vector<std::string> hdrs = {
        "apikey: " + cfg.supabaseAnonKey,
        "Authorization: Bearer " + sess.accessToken
      };
      HttpRequest(cfg.supabaseUrl, "POST", "/auth/v1/logout", "", hdrs);
    }
    std::lock_guard<std::mutex> lk(mu_);
    sess_.Clear();
    DeleteSessionFile(dataDir_);
  }

  bool FetchCookies(std::string& outCookiesJson, int& outCount,
                    std::string& outUpdatedAt, std::string& outErr) {
    outCookiesJson.clear();
    outCount = 0;
    outUpdatedAt.clear();

    for (int attempt = 0; attempt < 2; ++attempt) {
      Config cfg = GetConfig();
      Session sess = GetSession();
      if (!cfg.IsValid() || !sess.IsSignedIn()) {
        outErr = "Not signed in.";
        return false;
      }

      std::string path = "/rest/v1/user_cookies?user_id=eq." + sess.userId +
                         "&select=cookies_json,cookie_count,updated_at";
      std::vector<std::string> hdrs = {
        "apikey: " + cfg.supabaseAnonKey,
        "Authorization: Bearer " + sess.accessToken,
        "Accept: application/json"
      };
      HttpResponse r = HttpRequest(cfg.supabaseUrl, "GET", path, "", hdrs);
      if (r.status == 401 && attempt == 0) {
        std::string refErr;
        if (RefreshSession(refErr)) continue;
      }
      if (r.status < 200 || r.status >= 300) {
        outErr = ExtractError(r);
        return false;
      }

      json::Value arr;
      if (!json::Parse(r.body, arr) || arr.type != json::Value::J_ARR) {
        outErr = "Unexpected response from Supabase.";
        return false;
      }
      if (arr.arrVal.empty()) {
        outCookiesJson = "[]";
        outCount = 0;
        return true;
      }
      const json::Value& row = arr.arrVal[0];
      std::string rawStored = row.GetStr("cookies_json", "[]");
      if (!crypto::DecryptCookies(sess.userId, rawStored, outCookiesJson)) {
        outErr = "Failed to decrypt cloud cookies.";
        return false;
      }
      outCount = (int)row.GetInt("cookie_count", 0);
      outUpdatedAt = row.GetStr("updated_at");
      return true;
    }
    return false;
  }

  bool SaveCookies(const std::string& cookiesJson, int cookieCount, std::string& outErr) {
    for (int attempt = 0; attempt < 2; ++attempt) {
      Config cfg = GetConfig();
      Session sess = GetSession();
      if (!cfg.IsValid() || !sess.IsSignedIn()) {
        outErr = "Not signed in.";
        return false;
      }

      char cntBuf[32];
      snprintf(cntBuf, sizeof(cntBuf), "%d", cookieCount);

      std::string storedPayload;
      if (!crypto::EncryptCookies(sess.userId, cookiesJson, storedPayload)) {
        outErr = "Cookie encryption failed.";
        return false;
      }

      std::string payload = "{\"user_id\":\"" + json::Escape(sess.userId) +
                            "\",\"cookies_json\":\"" + json::Escape(storedPayload) +
                            "\",\"cookie_count\":" + cntBuf + "}";

      std::vector<std::string> hdrs = {
        "apikey: " + cfg.supabaseAnonKey,
        "Authorization: Bearer " + sess.accessToken,
        "Content-Type: application/json",
        "Prefer: resolution=merge-duplicates,return=minimal"
      };

      HttpResponse r = HttpRequest(cfg.supabaseUrl, "POST",
                                   "/rest/v1/user_cookies?on_conflict=user_id",
                                   payload, hdrs);
      if (r.status == 401 && attempt == 0) {
        std::string refErr;
        if (RefreshSession(refErr)) continue;
      }
      if (r.status < 200 || r.status >= 300) {
        outErr = ExtractError(r);
        return false;
      }
      return true;
    }
    return false;
  }

  struct VaultEntry {
    std::string id;
    std::string siteOrigin;
    std::string username;
    std::string password;
    std::string updatedAt;
  };

  bool SaveVaultEntry(const std::string& masterPass, const std::string& siteOrigin,
                      const std::string& username, const std::string& password, std::string& outErr) {
    if (masterPass.empty() || siteOrigin.empty() || username.empty() || password.empty()) {
      outErr = "Master password, site, username, and password are required.";
      return false;
    }
    uint8_t salt[16] = {};
    if (BCryptGenRandom(nullptr, salt, sizeof(salt), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
      outErr = "RNG failed.";
      return false;
    }
    uint8_t key[32] = {};
    if (!crypto::DeriveVaultKeyPBKDF2(masterPass, salt, sizeof(salt), key)) {
      outErr = "Key derivation failed.";
      return false;
    }
    std::string userEnc, passEnc;
    bool encOk = crypto::EncryptWithKey(key, username, userEnc) &&
                 crypto::EncryptWithKey(key, password, passEnc);
    SecureZeroMemory(key, sizeof(key));
    if (!encOk) {
      outErr = "Vault encryption failed.";
      return false;
    }
    std::string saltB64 = crypto::Base64Encode(salt, sizeof(salt));

    for (int attempt = 0; attempt < 2; ++attempt) {
      Config cfg = GetConfig();
      Session sess = GetSession();
      if (!cfg.IsValid() || !sess.IsSignedIn()) {
        outErr = "Not signed in.";
        return false;
      }
      std::string payload = "{\"user_id\":\"" + json::Escape(sess.userId) +
                            "\",\"site_origin\":\"" + json::Escape(siteOrigin) +
                            "\",\"username_enc\":\"" + json::Escape(userEnc) +
                            "\",\"password_enc\":\"" + json::Escape(passEnc) +
                            "\",\"iv\":\"gcm\",\"auth_tag\":\"gcm\",\"salt\":\"" + json::Escape(saltB64) + "\"}";
      std::vector<std::string> hdrs = {
        "apikey: " + cfg.supabaseAnonKey,
        "Authorization: Bearer " + sess.accessToken,
        "Content-Type: application/json",
        "Prefer: resolution=merge-duplicates,return=minimal"
      };
      HttpResponse r = HttpRequest(cfg.supabaseUrl, "POST",
                                   "/rest/v1/user_vault?on_conflict=user_id,site_origin,username_enc",
                                   payload, hdrs);
      if (r.status == 401 && attempt == 0) {
        std::string refErr;
        if (RefreshSession(refErr)) continue;
      }
      if (r.status < 200 || r.status >= 300) {
        outErr = ExtractError(r);
        return false;
      }
      return true;
    }
    return false;
  }

  bool LoadVaultEntries(const std::string& masterPass, std::vector<VaultEntry>& outEntries, std::string& outErr) {
    outEntries.clear();
    if (masterPass.empty()) {
      outErr = "Master password required.";
      return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
      Config cfg = GetConfig();
      Session sess = GetSession();
      if (!cfg.IsValid() || !sess.IsSignedIn()) {
        outErr = "Not signed in.";
        return false;
      }
      std::string path = "/rest/v1/user_vault?user_id=eq." + sess.userId +
                         "&select=id,site_origin,username_enc,password_enc,salt,updated_at&order=updated_at.desc";
      std::vector<std::string> hdrs = {
        "apikey: " + cfg.supabaseAnonKey,
        "Authorization: Bearer " + sess.accessToken,
        "Accept: application/json"
      };
      HttpResponse r = HttpRequest(cfg.supabaseUrl, "GET", path, "", hdrs);
      if (r.status == 401 && attempt == 0) {
        std::string refErr;
        if (RefreshSession(refErr)) continue;
      }
      if (r.status < 200 || r.status >= 300) {
        outErr = ExtractError(r);
        return false;
      }
      json::Value arr;
      if (!json::Parse(r.body, arr) || arr.type != json::Value::J_ARR) {
        outErr = "Unexpected response from Supabase.";
        return false;
      }
      for (const auto& row : arr.arrVal) {
        std::vector<uint8_t> salt;
        if (!crypto::Base64Decode(row.GetStr("salt"), salt) || salt.empty()) continue;
        uint8_t key[32] = {};
        if (!crypto::DeriveVaultKeyPBKDF2(masterPass, salt.data(), salt.size(), key)) continue;
        VaultEntry ve;
        ve.id = row.GetStr("id");
        ve.siteOrigin = row.GetStr("site_origin");
        ve.updatedAt = row.GetStr("updated_at");
        bool ok = crypto::DecryptWithKey(key, row.GetStr("username_enc"), ve.username) &&
                  crypto::DecryptWithKey(key, row.GetStr("password_enc"), ve.password);
        SecureZeroMemory(key, sizeof(key));
        if (ok) outEntries.push_back(std::move(ve));
      }
      return true;
    }
    return false;
  }

  bool DeleteVaultEntry(const std::string& entryId, std::string& outErr) {
    if (entryId.empty()) {
      outErr = "Missing entry ID.";
      return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
      Config cfg = GetConfig();
      Session sess = GetSession();
      if (!cfg.IsValid() || !sess.IsSignedIn()) {
        outErr = "Not signed in.";
        return false;
      }
      std::string path = "/rest/v1/user_vault?id=eq." + entryId + "&user_id=eq." + sess.userId;
      std::vector<std::string> hdrs = {
        "apikey: " + cfg.supabaseAnonKey,
        "Authorization: Bearer " + sess.accessToken
      };
      HttpResponse r = HttpRequest(cfg.supabaseUrl, "DELETE", path, "", hdrs);
      if (r.status == 401 && attempt == 0) {
        std::string refErr;
        if (RefreshSession(refErr)) continue;
      }
      if (r.status < 200 || r.status >= 300) {
        outErr = ExtractError(r);
        return false;
      }
      return true;
    }
    return false;
  }

 private:
  std::mutex mu_;
  std::string dataDir_;
  Config cfg_;
  Session sess_;
};

} // namespace sb
