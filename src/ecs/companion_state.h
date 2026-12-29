#pragma once

// The Companion's state (companion_system.h): which entity it shows, what
// has been read for it, and the reads in flight. One entity at a time; a
// read that lands for an entity the reader has left is dropped.

#include <future>
#include <optional>
#include <string>
#include <vector>

#include "../api/client.h"
#include "../api/companion_wire.h"
#include "../ui/raw_patch.h"

namespace ecs {

struct CompanionState {
    bool open = false;
    char kind = 'D';        // 'D' a diff, 'T' a task
    std::string number;     // digits only
    std::uint64_t generation = 0;

    // A diff.
    std::optional<api::companion::Diff> diff;
    int selectedFile = -1;
    std::optional<std::vector<api::companion::Hunk>> hunks;
    std::string fileError;
    // The raw patch fallback for the selected file (ui/raw_patch.h).
    // The prepared patch belongs to the hunks beside it and resets with
    // them, so it can't outlive the file it was built from.
    bool showRaw = false;
    bool rawDecided = false;  // the size check ran for these hunks
    bool rawTooBig = false;
    std::size_t rawOffset = 0;
    std::optional<hanabi::raw_patch::Patch> rawPatch;

    // A task.
    std::optional<api::companion::Task> task;
    std::optional<api::companion::Project> project;
    int page = 0;  // 0 Overview, 1 Comments, 2 Related
    std::optional<api::companion::Related> related;
    std::string relatedError;
    bool relatedAsked = false;
    bool requestRelated = false;
    std::future<api::Result<nlohmann::json>> relatedFuture;
    std::uint64_t relatedGen = 0;
    std::optional<std::vector<api::companion::Comment>> comments;
    std::string commentsError;
    bool commentsAsked = false;

    std::string error;  // the document's own failure, one sentence

    // Requests (one-shot).
    bool requestLoad = false;
    int requestFile = -1;
    bool requestComments = false;

    // In flight.
    std::future<api::Result<nlohmann::json>> docFuture;
    std::future<api::Result<nlohmann::json>> fileFuture;
    std::future<api::Result<nlohmann::json>> commentsFuture;
    std::uint64_t docGen = 0, fileGen = 0, commentsGen = 0;

    void open_entity(char k, const std::string& n) {
        open = true;
        kind = k;
        number = n;
        ++generation;
        diff.reset();
        selectedFile = -1;
        hunks.reset();
        fileError.clear();
        showRaw = false;
        rawDecided = false;
        rawTooBig = false;
        rawOffset = 0;
        rawPatch.reset();
        task.reset();
        project.reset();
        page = 0;
        comments.reset();
        commentsError.clear();
        commentsAsked = false;
        related.reset();
        relatedError.clear();
        relatedAsked = false;
        requestRelated = false;
        error.clear();
        requestLoad = true;
    }
};

}  // namespace ecs
