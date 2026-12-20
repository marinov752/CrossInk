#include "BookFusionStatus.h"

namespace bookfusion {

const char* statusName(const Status status) {
  switch (status) {
    case Status::Ok:
      return "Ok";
    case Status::ReadFailed:
      return "ReadFailed";
    case Status::ParseError:
      return "ParseError";
    case Status::TooDeep:
      return "TooDeep";
    case Status::NotFound:
      return "NotFound";
    case Status::OutOfRange:
      return "OutOfRange";
    case Status::SurrogateSplit:
      return "SurrogateSplit";
    case Status::AssertionMismatch:
      return "AssertionMismatch";
    case Status::BadCfi:
      return "BadCfi";
    case Status::EditionMismatch:
      return "EditionMismatch";
    case Status::Unsupported:
      return "Unsupported";
    case Status::NoMemory:
      return "NoMemory";
  }
  return "Unknown";
}

}  // namespace bookfusion
