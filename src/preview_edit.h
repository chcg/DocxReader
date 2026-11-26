#pragma once

#include "Scintilla.h"
#include <string_view>

enum class PreviewEdit { applied, restored, inconsistent, changed };
enum class PreviewState { fresh, ready, inconsistent };

// The sender is bound to one document for the entire operation.
template<class Send>
PreviewEdit replacePreview(Send send, std::string_view text, PreviewState state = PreviewState::ready) {
    const auto oldLength = send(SCI_GETLENGTH);
    if (state == PreviewState::fresh && (oldLength || send(SCI_GETMODIFY) || !send(SCI_GETREADONLY)))
        return PreviewEdit::changed;
    send(SCI_SETCODEPAGE, SC_CP_UTF8);
    send(SCI_SETREADONLY, FALSE);
    send(SCI_SETUNDOCOLLECTION, FALSE);
    send(SCI_SETSTATUS, SC_STATUS_OK);
    // Append before deleting: allocation failure cannot discard the previous preview.
    send(SCI_APPENDTEXT, text.size(), reinterpret_cast<LPARAM>(text.data()));
    const auto length = send(SCI_GETLENGTH);
    const bool appended = send(SCI_GETSTATUS) == SC_STATUS_OK &&
                          length == oldLength + static_cast<LRESULT>(text.size());
    if (appended && oldLength) send(SCI_DELETERANGE, 0, oldLength);
    const auto after = send(SCI_GETLENGTH);
    auto result = PreviewEdit::inconsistent;
    if (appended && send(SCI_GETSTATUS) == SC_STATUS_OK && after == static_cast<LRESULT>(text.size())) {
        result = PreviewEdit::applied;
    } else if (!appended || after == length) {
        // Only an append affected the document. Its original prefix is still intact.
        if (after > oldLength) {
            send(SCI_SETSTATUS, SC_STATUS_OK);
            send(SCI_DELETERANGE, oldLength, after - oldLength);
            if (send(SCI_GETSTATUS) == SC_STATUS_OK && send(SCI_GETLENGTH) == oldLength)
                result = PreviewEdit::restored;
        } else if (after == oldLength) result = PreviewEdit::restored;
    }
    if (result == PreviewEdit::applied || (result == PreviewEdit::restored && state != PreviewState::inconsistent))
        send(SCI_SETSAVEPOINT);
    send(SCI_SETUNDOCOLLECTION, TRUE);
    send(SCI_SETREADONLY, TRUE);
    return result;
}
