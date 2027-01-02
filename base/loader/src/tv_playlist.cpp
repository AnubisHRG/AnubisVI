#include "ol_loader/tv_playlist.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>

namespace ol::loader {

namespace {

std::string_view trimmed(std::string_view text) {
    const auto isSpace = [](char letter) { return std::isspace(static_cast<uint8_t>(letter)) != 0; };
    while (!text.empty() && isSpace(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && isSpace(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

/* Cut to fit, without cutting a UTF-8 letter in half. */
std::string fitted(std::string_view text, size_t most) {
    text = trimmed(text);
    if (text.size() > most) {
        text = text.substr(0, most);
        while (!text.empty() && (static_cast<uint8_t>(text.back()) & 0xc0U) == 0x80) {
            text.remove_suffix(1);
        }
        if (!text.empty() && static_cast<uint8_t>(text.back()) >= 0xc0) {
            text.remove_suffix(1); /* the first byte of a letter whose rest was cut off */
        }
        text = trimmed(text);
    }
    return std::string(text);
}

bool startsWith(std::string_view text, std::string_view start) {
    return text.size() >= start.size() &&
           std::ranges::equal(text.substr(0, start.size()), start, [](char a, char b) {
               return std::tolower(static_cast<uint8_t>(a)) == std::tolower(static_cast<uint8_t>(b));
           });
}

/* The value of name="..." in an #EXTINF line, or "" when it is not there. */
std::string attributeOf(std::string_view line, std::string_view name) {
    for (size_t at = 0; at + name.size() < line.size(); at++) {
        if (!startsWith(line.substr(at), name) || line[at + name.size()] != '=') {
            continue;
        }
        std::string_view rest = line.substr(at + name.size() + 1);
        if (!rest.empty() && rest.front() == '"') {
            rest.remove_prefix(1);
            const size_t end = rest.find('"');
            return std::string(rest.substr(0, end == std::string_view::npos ? rest.size() : end));
        }
        const size_t end = rest.find_first_of(" ,");
        return std::string(rest.substr(0, end == std::string_view::npos ? rest.size() : end));
    }
    return {};
}

/* The name after the comma that is not inside quotes, or "" when there is none. */
std::string nameOf(std::string_view line) {
    bool inQuotes = false;
    for (size_t at = 0; at < line.size(); at++) {
        if (line[at] == '"') {
            inQuotes = !inQuotes;
        } else if (line[at] == ',' && !inQuotes) {
            return std::string(trimmed(line.substr(at + 1)));
        }
    }
    return {};
}

/* A name for a channel that has none: the host of its address, or the last part of its path. */
std::string nameFromUrl(std::string_view url) {
    if (const size_t scheme = url.find("://"); scheme != std::string_view::npos) {
        url.remove_prefix(scheme + 3);
        const size_t slash = url.find('/');
        if (slash != std::string_view::npos && slash + 1 < url.size()) {
            const std::string_view path = url.substr(slash + 1);
            const size_t last = path.rfind('/');
            const std::string_view leaf = last == std::string_view::npos ? path : path.substr(last + 1);
            if (!leaf.empty()) {
                return std::string(leaf);
            }
        }
        return std::string(url.substr(0, slash == std::string_view::npos ? url.size() : slash));
    }
    const size_t last = url.rfind('/');
    return std::string(last == std::string_view::npos ? url : url.substr(last + 1));
}

bool isAddress(std::string_view line) {
    /* An address has no spaces and a scheme or a path. Anything else is not a channel. */
    return !line.empty() && line.find_first_of(" \t") == std::string_view::npos &&
           (line.find("://") != std::string_view::npos || line.front() == '/');
}

} // namespace

std::vector<TvChannel> parsePlaylist(std::string_view text, std::string_view fallbackGroup, size_t most) {
    std::vector<TvChannel> channels;
    if (text.size() > mostPlaylistBytes) {
        text = text.substr(0, mostPlaylistBytes);
    }
    if (startsWith(text, "\xef\xbb\xbf")) { /* a byte-order mark some editors leave */
        text.remove_prefix(3);
    }
    std::string group = fitted(fallbackGroup, mostChannelGroup);
    std::string pendingName;
    std::string pendingGroup;
    bool hasPending = false;

    while (!text.empty() && channels.size() < most) {
        const size_t end = text.find('\n');
        std::string_view line = trimmed(text.substr(0, end == std::string_view::npos ? text.size() : end));
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        if (line.empty()) {
            continue;
        }
        if (startsWith(line, "#EXTINF:")) {
            pendingName = nameOf(line);
            pendingGroup = attributeOf(line, "group-title");
            hasPending = true;
        } else if (startsWith(line, "#EXTGRP:")) {
            group = fitted(line.substr(8), mostChannelGroup);
            if (group.empty()) {
                group = fitted(fallbackGroup, mostChannelGroup);
            }
        } else if (line.front() == '#') {
            continue; /* #EXTM3U and the rest say nothing about the next channel */
        } else if (isAddress(line) && line.size() <= mostChannelUrl) {
            TvChannel channel;
            channel.url = std::string(line);
            channel.name = fitted(hasPending && !pendingName.empty() ? pendingName : nameFromUrl(line),
                                  mostChannelName);
            if (channel.name.empty()) {
                channel.name = "Channel";
            }
            channel.group = fitted(hasPending && !pendingGroup.empty() ? pendingGroup : group, mostChannelGroup);
            channels.push_back(std::move(channel));
            hasPending = false;
            pendingName.clear();
            pendingGroup.clear();
        } else {
            hasPending = false; /* what followed the #EXTINF was not an address; it is not a channel */
            pendingName.clear();
            pendingGroup.clear();
        }
    }
    return channels;
}

} // namespace ol::loader
