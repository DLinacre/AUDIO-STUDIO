#pragma once

#include "../audio/engine.h"
#include "../library/library.h"

#include <cstdint>
#include <string>
#include <vector>

namespace studio::copilot {

struct SuggestedRepairAction {
  std::string id;          // e.g. "reset_bypass_dsp", "reinit_endpoints", "reset_channel_balance"
  std::string label;       // User-facing button text
  std::string description; // Plain explanation of what it changes
  std::string target_id;   // Optional endpoint or track ID
  bool requires_confirmation = true;
};

struct CopilotResponse {
  bool ok = true;
  bool used_local_llm = false;
  std::string model_used;
  std::string answer;
  std::vector<SuggestedRepairAction> suggested_actions;
  std::string diagnostic_summary;
};

struct LocalAiDiscovery {
  bool ollama_reachable = false;
  std::string ollama_endpoint;
  std::vector<std::string> installed_models;
  bool llama_cpp_reachable = false;
  std::string llama_cpp_endpoint;
  std::vector<std::string> llama_cpp_models;
  std::string recommended_lightweight_model = "qwen3.5:0.8b (Q4_K_M ~533 MB)";
  std::string recommended_alt_model = "qwen3:1.7b (Q4_K_M)";
  bool whisper_configured = false;
  bool speech_available = false;
};

struct LyricsContextInfo {
  std::string track_title;
  std::string track_artist;
  std::string lyrics_state;     // "idle", "ready", "not_found", "error"
  std::string lyrics_source;
  bool lyrics_synced = false;
  std::string desktop_phase;    // e.g. "attached", "failed"
  std::string desktop_detail;
};

struct ParsedLocalEndpoint {
  bool valid = false;
  std::string host;
  uint16_t port = 0;
  std::string base_path;  // empty or "/prefix" without trailing slash
  std::string normalized_url;
  std::string error;
};

// Validates that an AI backend endpoint is strictly local loopback HTTP
// (http://127.0.0.1:<port> or http://localhost:<port>) so diagnostic data
// never leaves the user's machine.
ParsedLocalEndpoint parse_local_endpoint(const std::string& url, uint16_t default_port);

// Portable request/response builders & parsers (unit-tested on all platforms).
std::string build_grounded_prompt(const std::string& question,
                                  const std::string& diagnostic_summary);
std::string build_ollama_chat_payload(const std::string& model,
                                      const std::string& prompt,
                                      bool use_gpu);
std::string build_llama_cpp_chat_payload(const std::string& model,
                                         const std::string& prompt);
bool parse_ollama_tags_response(const std::string& body,
                                std::vector<std::string>& models_out);
bool parse_ollama_chat_response(const std::string& body, std::string& content_out);
bool parse_llama_cpp_models_response(const std::string& body,
                                     std::vector<std::string>& models_out);
bool parse_llama_cpp_chat_response(const std::string& body, std::string& content_out);

// Pure deterministic diagnostic analyzer (works 100% offline with zero LLM).
// Evaluates genuine EngineDiagnostics + LyricsContextInfo and produces grounded
// explanations and safe, approved repair actions.
CopilotResponse analyze_deterministic(const std::string& question,
                                      const studio::audio::EngineDiagnostics& diag,
                                      const LyricsContextInfo& lyr);

// Executes ONLY whitelisted, safe internal repairs (never shell/PowerShell).
bool apply_safe_repair_action(const SuggestedRepairAction& action,
                              studio::audio::AudioEngine& engine,
                              studio::library::MusicLibrary& library,
                              std::string& result_message);

// Local discovery & optional LLM / Whisper / SAPI helpers
LocalAiDiscovery probe_local_ai(const studio::library::StudioSettings& settings);

CopilotResponse ask_copilot(const std::string& question,
                            const studio::audio::EngineDiagnostics& diag,
                            const LyricsContextInfo& lyr,
                            const studio::library::StudioSettings& settings);

#ifdef _WIN32
// Optional built-in Windows SAPI 5 spoken assistant (no internet required).
bool speak_text_windows(const std::string& text, bool async = true);
#endif

// Optional offline whisper.cpp transcription for user-owned local audio files.
// Output is explicitly marked unverified until reviewed and saved by the user.
bool transcribe_local_audio_whisper(const std::string& whisper_exe,
                                    const std::string& model_path,
                                    const std::string& audio_wav_path,
                                    std::string& out_lrc,
                                    std::string& err_out);

}  // namespace studio::copilot
