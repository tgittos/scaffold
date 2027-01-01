#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "../components/markdown_parse.hpp"
#include "../components/select_list.hpp"
#include "../components/table.hpp"
#include "../media/frame_host.hpp"

namespace tui::app {

enum class TurnKind { User, Continue, Unsaved };
enum class Level { Info, Warn, Error };
enum class ItemKind { UserMessage, Thinking, Answer, ToolGroup, Notice, Error, CommandOutput, Table };

/* One open media view. The pixels live in the FrameHost; the transcript shows
 * the view where a reply embeds it (`![title](media:<view_id>)`), not here.
 * `status` is the plugin's capability status as last reported by media/status;
 * `opened_turn` is the turn it was opened in (0 outside a turn), and
 * `referenced` says a reply block has embedded it. */
struct MediaItem {
    std::string view_id;
    std::string plugin;
    int cols = 1;
    int rows = 1;
    std::string title;
    bool focused = false;
    std::string status;
    bool referenced = false;
    uint64_t opened_turn = 0;
    bool operator==(const MediaItem&) const = default;
};

/* A plugin's last reported capability, from media/status. */
struct MediaCapability {
    std::string status;
    std::string hint;
    bool operator==(const MediaCapability&) const = default;
};

/* A committed piece of the transcript. Answer and Thinking carry blocks;
 * the rest carry text, one or more lines without a trailing newline. */
struct TranscriptItem {
    ItemKind kind;
    std::vector<MdBlock> blocks;
    std::string text;
    Level level = Level::Info;
    bool err = false;  // belongs on stderr
    std::optional<TableProps> table;  // ItemKind::Table
    uint64_t seq = 0;                 // insertion order: a plain sink skips what it wrote
};

struct ToolActivity {
    std::string id, name, args, progress;
    int64_t started_ms = 0;
    bool operator==(const ToolActivity&) const = default;
};

/* A running subagent, or a background shell task when shell is set. */
struct RunningWork {
    std::string task;
    int elapsed = 0;  // seconds
    bool shell = false;
};

struct Status {
    std::string model;
    int context_window = 0;
    int prompt_tokens = 0;
    int completion_tokens = 0;
    int last_response_tokens = 0;
    int mode = 0;
    std::vector<RunningWork> agents;
    bool context_known = false;
    std::string plugins;  // plugin status segments, already joined
};

/* A list of options shown in place of the prompt until one is picked. */
struct Choice {
    std::string title;
    std::vector<SelectItem> items;
    std::string initial;  // value highlighted when it opens
    bool operator==(const Choice&) const = default;
};

struct AppState {
    std::vector<TranscriptItem> transcript;
    MarkdownStream answer;
    MarkdownStream thinking;
    std::optional<TurnKind> turn;
    std::vector<ToolActivity> tools;
    std::vector<std::string> queued;    // follow-ups: run after the turn
    std::vector<std::string> steering;  // enter the running turn before its next request
    Status status;
    std::optional<std::string> open_view;
    std::optional<Choice> choice;
    bool busy = false;
    size_t turn_first_item = 0;  // transcript index where the current turn's items begin
    /* The media frame host the media items belong to; UI thread only, not
     * owned. NULL under the plain sink without a frame host: blocks then
     * draw their text fallback and frames are dropped. */
    tui::FrameHost* media_host = nullptr;
    /* The open media views, by view id: a view exists from media/open until
     * media/close (or the end of the turn it was opened in, when no reply
     * embedded it). Reply blocks draw themselves from this and the host. */
    std::map<std::string, MediaItem> media_views;
    std::map<std::string, MediaCapability> media_capabilities;  // by plugin
    uint64_t turn_seq = 0;  // counts turns: a view records the one it opened in
    /* Whether a reply block embedded a view in this turn (any view, even one
     * opened in an earlier turn): the end of the turn then closes dropped
     * drafts silently instead of warning. Reset at TurnStart. */
    bool turn_embedded_view = false;
    /* The media view holding input focus (exclusive), as last reported by
     * ev::MediaFocus: key, paste and mouse events inside its rect go to its
     * plugin as media/input. Empty when no view is focused. */
    std::optional<std::string> focused_view;
    uint64_t next_seq = 1;       // next TranscriptItem::seq
    uint64_t revision = 0;       // bumped by every reduce(); views subscribe to it
};

namespace ev {
struct TurnStart { TurnKind kind; std::string user_text; };
struct TextDelta { std::string bytes; };
struct ThinkingDelta { std::string bytes; };
struct RoundEnd { int input_tokens = 0, output_tokens = 0; };
struct ToolStart { std::string id, name, args; };  // args: the display summary
struct ToolProgress { std::string id, line; };
struct ToolEnd { std::string id, name; bool ok = true; std::string result; };
struct ToolStop { std::string id; };     // removes the activity, no transcript line
struct ToolLine { std::string text; };  // one formatted result line for the tool group
struct TurnEnd { bool ok = true; bool cancelled = false; std::string error; bool context_full = false; };
struct Notice { Level level = Level::Info; std::string text; };
struct StatusPatch {
    std::optional<std::string> model;
    std::optional<int> context_window, prompt_tokens, completion_tokens, last_response_tokens, mode;
    std::optional<std::vector<RunningWork>> agents;
    bool invalidate_context = false;
    std::optional<std::string> plugins;
};
struct Print { bool is_err = false; std::string text; };  // one or more complete lines
struct Queued { std::vector<std::string> pending; bool steering = false; };
struct Steered { std::string text; };  // a user message that entered the running turn
struct OpenView { std::string name; std::string args; };
struct Table { TableProps table; };
struct OpenChoice { Choice choice; };
struct CloseChoice {};
struct MediaOpen {
    std::string plugin, view, title, kind;
    int cols = 0, rows = 0;
};
struct MediaLayout { std::string view; int cols = 0, rows = 0; };
/* A frame's payload: the validated PNG base64 and the image's pixel size. */
struct MediaFrame {
    std::string view;
    uint64_t frame = 0;
    ImageBuffer buffer;
    int cols = 0, rows = 0;
};
/* A frame whose transport is not "png": acknowledged shown:false, credit:true. */
struct MediaFrameRejected { std::string view; uint64_t frame = 0; };
struct MediaClose { std::string view, reason; };
struct MediaStatus { std::string plugin, status, hint; };
/* Focus moved (a click on a block, Esc): the host already changed it; this
 * keeps the transcript item, and so the next render, in step. */
struct MediaFocus { std::string view; bool focused = false; };
}  // namespace ev

using Event = std::variant<ev::TurnStart, ev::TextDelta, ev::ThinkingDelta, ev::RoundEnd, ev::ToolStart, ev::ToolProgress,
                           ev::ToolEnd, ev::ToolStop, ev::ToolLine, ev::TurnEnd, ev::Notice, ev::StatusPatch, ev::Print, ev::Queued, ev::Steered, ev::OpenView, ev::Table, ev::OpenChoice, ev::CloseChoice,
                           ev::MediaOpen, ev::MediaLayout, ev::MediaFrame, ev::MediaFrameRejected, ev::MediaClose, ev::MediaStatus, ev::MediaFocus>;

void reduce(AppState& s, Event e, int64_t now_ms);

}  // namespace tui::app
