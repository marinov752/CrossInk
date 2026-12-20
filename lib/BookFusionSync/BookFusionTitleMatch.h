#pragma once

// Title linking for books without a sidecar (DESIGN.md §5.2 step 2): search
// BookFusion by the OPF title, then accept only a unique, exact, normalised
// title match in EPUB format whose authors agree with the book's (when the
// book names an author). Anything else leaves the book unsynced; the caller
// records the attempt in linklog (24 h backoff).
//
// Normalisation: canonical composition (NFC) through lib/Utf8's compact
// composition table (utf8ComposePair: Latin, Greek, Cyrillic, Vietnamese and
// Hangul; marks it does not know stay decomposed, the same way on both sides),
// ASCII case folding only, leading/trailing whitespace trimmed and whitespace
// runs (ASCII, NBSP, U+2000-200A, U+202F, U+205F, U+3000) collapsed to one
// space. Comparisons run on the fly without buffers.

#include <cstddef>
#include <cstdint>

#include "BookFusionApi.h"

namespace bookfusion {
namespace titlematch {

// Normalised copy of `in`. False when it did not fit (out then holds a
// UTF-8-safe prefix) or the arguments are invalid.
bool normalize(const char* in, char* out, size_t outSize);

// Normalised equality.
bool titlesEqual(const char* a, const char* b);

// True when the book's author agrees with one of the candidate's authors:
// every word of that candidate author appears among the local author's words
// (words split on whitespace and , ; & . / ( ), compared normalised). So
// "John Sample" matches "John Sample", "Sample, John" and "John Sample, Jane Doe"
// (CrossInk joins several dc:creator with ", "), but not "J. Sample".
// `candidateAuthors` holds names separated by '\n' (SearchCandidate::authors).
// An empty local author matches anything; empty candidate authors match
// nothing.
bool authorMatches(const char* localAuthor, const char* candidateAuthors);

enum class LinkMatch : uint8_t {
  Linked,        // exactly one id passed every check: outId
  NoLocalTitle,  // the book has no title to match on
  NoMatch,       // no candidate passed
  Ambiguous,     // several distinct ids passed
};
const char* linkMatchName(LinkMatch match);

// Applies the rules above to parsed search results. Candidates with a
// truncated title, a non-"epub" format or id 0 never match.
LinkMatch pickTitleLink(const char* localTitle, const char* localAuthor, const api::SearchCandidate* candidates,
                        size_t count, uint64_t& outId);

}  // namespace titlematch
}  // namespace bookfusion
