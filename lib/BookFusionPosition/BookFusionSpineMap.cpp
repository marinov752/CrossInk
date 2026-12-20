#include "BookFusionSpineMap.h"

#include <Logging.h>
#include <Memory.h>
#include <XmlParserUtils.h>

#include <algorithm>
#include <cstring>

#include "BookFusionCfi.h"

namespace bookfusion {

namespace {

// Same rule as ContentOpfParser's isOpfElement: the OPF namespace, or no namespace at all.
constexpr char kOpfNamespace[] = "http://www.idpf.org/2007/opf|";
constexpr size_t kOpfNamespaceLen = sizeof(kOpfNamespace) - 1;
constexpr char kMagic[4] = {'B', 'F', 'S', 'M'};
constexpr size_t kHeaderSize = 4 + 1 + 1 + 4 + 2 + 2 + 4 + 4;  // magic, version, flags, steps, counts, hashes
constexpr size_t kItemSize = 4 + 4 + 4 + 2;
constexpr size_t kChecksumSize = 4;

bool isOpfElement(const char* name, const char* localName) {
  if (strncmp(name, kOpfNamespace, kOpfNamespaceLen) == 0) return strcmp(name + kOpfNamespaceLen, localName) == 0;
  return strcmp(name, localName) == 0;
}

const char* attribute(const XML_Char** atts, const char* name) {
  if (!atts) return nullptr;
  for (int i = 0; atts[i]; i += 2) {
    if (strcmp(atts[i], name) == 0) return atts[i + 1];
  }
  return nullptr;
}

uint64_t fnv1a64(const char* text) {
  uint64_t hash = 14695981039346656037ull;
  for (const char* p = text; *p; ++p) {
    hash ^= static_cast<uint8_t>(*p);
    hash *= 1099511628211ull;
  }
  return hash;
}

uint32_t hashString(const char* text) { return fnv1a32(text, text ? strlen(text) : 0); }

uint32_t hashU32(uint32_t hash, const uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    hash ^= static_cast<uint8_t>(value >> shift);
    hash *= 16777619u;
  }
  return hash;
}

void putU16(uint8_t* out, const uint16_t value) {
  out[0] = static_cast<uint8_t>(value);
  out[1] = static_cast<uint8_t>(value >> 8);
}
void putU32(uint8_t* out, const uint32_t value) {
  for (int i = 0; i < 4; ++i) out[i] = static_cast<uint8_t>(value >> (8 * i));
}
uint16_t getU16(const uint8_t* in) { return static_cast<uint16_t>(in[0] | (in[1] << 8)); }
uint32_t getU32(const uint8_t* in) {
  return static_cast<uint32_t>(in[0]) | (static_cast<uint32_t>(in[1]) << 8) | (static_cast<uint32_t>(in[2]) << 16) |
         (static_cast<uint32_t>(in[3]) << 24);
}

uint32_t checksum(const uint8_t* data, const size_t len) { return fnv1a32(reinterpret_cast<const char*>(data), len); }

}  // namespace

// ---------------------------------------------------------------------------------------------------------
// SpineCfiMap

void SpineCfiMap::clear() {
  items_.reset();
  packageStep_ = 0;
  spineIdHash_ = 0;
  editionHash_ = 0;
  itemrefCount_ = 0;
  crossInkSpineCount_ = 0;
  valid_ = false;
}

int SpineCfiMap::itemrefForSpine(const int crossInkSpineIndex) const {
  if (!valid_ || crossInkSpineIndex < 0) return -1;
  for (uint16_t i = 0; i < itemrefCount_; ++i) {
    if (items_[i].crossInkSpine == crossInkSpineIndex) return i;
  }
  return -1;
}

int SpineCfiMap::itemrefForStep(const uint32_t itemStep) const {
  if (!valid_) return -1;
  for (uint16_t i = 0; i < itemrefCount_; ++i) {
    if (items_[i].itemStep == itemStep) return i;
  }
  return -1;
}

Status SpineCfiMap::build(ChapterSource& source) {
  clear();
  auto builder = makeUniqueNoThrow<SpineCfiMapBuilder>();
  if (!builder || !builder->begin()) {
    LOG_ERR("BFP", "Spine map: out of memory");
    return Status::NoMemory;
  }
  if (!source.streamPackage(*builder)) {
    LOG_ERR("BFP", "Spine map: package document unreadable");
    return Status::ReadFailed;
  }
  return builder->finish(*this);
}

size_t SpineCfiMap::serializedSize() const {
  return valid_ ? kHeaderSize + static_cast<size_t>(itemrefCount_) * kItemSize + kChecksumSize : 0;
}

size_t SpineCfiMap::serialize(uint8_t* out, const size_t cap) const {
  const size_t size = serializedSize();
  if (size == 0 || !out || cap < size) return 0;
  uint8_t* p = out;
  memcpy(p, kMagic, 4);
  p += 4;
  *p++ = kFormatVersion;
  *p++ = 0;  // flags, reserved
  putU32(p, packageStep_);
  p += 4;
  putU16(p, itemrefCount_);
  p += 2;
  putU16(p, crossInkSpineCount_);
  p += 2;
  putU32(p, spineIdHash_);
  p += 4;
  putU32(p, editionHash_);
  p += 4;
  for (uint16_t i = 0; i < itemrefCount_; ++i) {
    const SpineCfiItem& item = items_[i];
    putU32(p, item.itemStep);
    putU32(p + 4, item.idrefHash);
    putU32(p + 8, item.idHash);
    putU16(p + 12, static_cast<uint16_t>(item.crossInkSpine));
    p += kItemSize;
  }
  putU32(p, checksum(out, static_cast<size_t>(p - out)));
  return size;
}

Status SpineCfiMap::deserialize(const uint8_t* data, const size_t len) {
  clear();
  if (!data || len < kHeaderSize + kChecksumSize || memcmp(data, kMagic, 4) != 0 || data[4] != kFormatVersion) {
    LOG_ERR("BFP", "Spine map blob: bad header");
    return Status::ParseError;
  }
  const uint16_t count = getU16(data + 10);
  if (count > kMaxItemrefs || len != kHeaderSize + static_cast<size_t>(count) * kItemSize + kChecksumSize ||
      getU32(data + len - kChecksumSize) != checksum(data, len - kChecksumSize)) {
    LOG_ERR("BFP", "Spine map blob: bad length or checksum");
    return Status::ParseError;
  }
  if (count > 0) {
    items_ = makeUniqueNoThrow<SpineCfiItem[]>(count);
    if (!items_) {
      LOG_ERR("BFP", "Spine map blob: out of memory (%u itemrefs)", static_cast<unsigned>(count));
      return Status::NoMemory;
    }
  }
  packageStep_ = getU32(data + 6);
  itemrefCount_ = count;
  crossInkSpineCount_ = getU16(data + 12);
  spineIdHash_ = getU32(data + 14);
  editionHash_ = getU32(data + 18);
  const uint8_t* p = data + kHeaderSize;
  for (uint16_t i = 0; i < count; ++i) {
    items_[i].itemStep = getU32(p);
    items_[i].idrefHash = getU32(p + 4);
    items_[i].idHash = getU32(p + 8);
    items_[i].crossInkSpine = static_cast<int16_t>(getU16(p + 12));
    p += kItemSize;
  }
  valid_ = true;
  return Status::Ok;
}

// ---------------------------------------------------------------------------------------------------------
// SpineCfiMapBuilder

SpineCfiMapBuilder::~SpineCfiMapBuilder() { destroyXmlParser(parser_); }

bool SpineCfiMapBuilder::begin() {
  destroyXmlParser(parser_);
  parser_ = XML_ParserCreateNS(nullptr, '|');
  if (!parser_) {
    LOG_ERR("BFP", "Spine map: no memory for the XML parser");
    status_ = Status::NoMemory;
    return false;
  }
  XML_SetUserData(parser_, this);
  XML_SetElementHandler(parser_, onStart, onEnd);
  status_ = Status::Ok;
  editionHash_ = fnv1a32Empty();
  spineIdHash_ = fnv1a32Empty();
  return true;
}

void SpineCfiMapBuilder::fail(const Status status) {
  if (status_ == Status::Ok) status_ = status;
  if (parser_) XML_StopParser(parser_, XML_FALSE);
}

size_t SpineCfiMapBuilder::write(const uint8_t value) { return write(&value, 1); }

size_t SpineCfiMapBuilder::write(const uint8_t* buffer, const size_t size) {
  if (!parser_ || status_ != Status::Ok) return 0;
  if (XML_Parse(parser_, reinterpret_cast<const char*>(buffer), static_cast<int>(size), XML_FALSE) ==
      XML_STATUS_ERROR) {
    if (status_ == Status::Ok) {
      LOG_ERR("BFP", "Spine map: OPF parse error: %s", XML_ErrorString(XML_GetErrorCode(parser_)));
      status_ = Status::ParseError;
    }
    return 0;
  }
  return size;
}

Status SpineCfiMapBuilder::finish(SpineCfiMap& out) {
  out.clear();
  if (!parser_) return status_ == Status::Ok ? Status::NoMemory : status_;
  if (status_ == Status::Ok && XML_Parse(parser_, "", 0, XML_TRUE) == XML_STATUS_ERROR) {
    LOG_ERR("BFP", "Spine map: OPF parse error: %s", XML_ErrorString(XML_GetErrorCode(parser_)));
    status_ = Status::ParseError;
  }
  destroyXmlParser(parser_);
  manifestIds_.reset();
  if (status_ != Status::Ok) return status_;
  if (!rootIsPackage_ || spineDepth_ == 0) {
    LOG_ERR("BFP", "Spine map: OPF has no package spine");
    return Status::ParseError;
  }
  out.items_ = std::move(items_);
  out.itemrefCount_ = itemCount_;
  out.packageStep_ = packageStep_;
  out.spineIdHash_ = spineIdHash_;
  out.crossInkSpineCount_ = crossInkSpineCount_;
  out.editionHash_ = hashU32(hashU32(editionHash_, packageStep_), itemCount_);
  out.valid_ = true;
  itemCount_ = itemCapacity_ = 0;
  return Status::Ok;
}

bool SpineCfiMapBuilder::appendManifestId(const uint64_t idHash) {
  if (manifestCount_ == manifestCapacity_) {
    const uint32_t capacity = manifestCapacity_ ? manifestCapacity_ * 2 : 64;
    auto grown = makeUniqueNoThrow<uint64_t[]>(capacity);
    if (!grown) return false;
    if (manifestCount_) memcpy(grown.get(), manifestIds_.get(), manifestCount_ * sizeof(uint64_t));
    manifestIds_ = std::move(grown);
    manifestCapacity_ = capacity;
  }
  manifestIds_[manifestCount_++] = idHash;
  return true;
}

bool SpineCfiMapBuilder::lookupManifestId(const uint64_t idHash) {
  if (manifestCount_ == 0) return false;
  if (manifestSorted_ != manifestCount_) {
    std::sort(manifestIds_.get(), manifestIds_.get() + manifestCount_);
    manifestSorted_ = manifestCount_;
  }
  return std::binary_search(manifestIds_.get(), manifestIds_.get() + manifestCount_, idHash);
}

bool SpineCfiMapBuilder::appendItem(const SpineCfiItem& item) {
  if (itemCount_ >= SpineCfiMap::kMaxItemrefs) return false;
  if (itemCount_ == itemCapacity_) {
    const uint16_t capacity =
        static_cast<uint16_t>(std::min<uint32_t>(itemCapacity_ ? itemCapacity_ * 2u : 32u, SpineCfiMap::kMaxItemrefs));
    auto grown = makeUniqueNoThrow<SpineCfiItem[]>(capacity);
    if (!grown) return false;
    for (uint16_t i = 0; i < itemCount_; ++i) grown[i] = items_[i];
    items_ = std::move(grown);
    itemCapacity_ = capacity;
  }
  items_[itemCount_++] = item;
  return true;
}

void XMLCALL SpineCfiMapBuilder::onStart(void* userData, const XML_Char* name, const XML_Char** atts) {
  auto* self = static_cast<SpineCfiMapBuilder*>(userData);
  if (self->status_ != Status::Ok) return;
  const uint32_t depth = ++self->depth_;  // depth of this element (root = 1)

  if (depth == 1) {
    self->rootIsPackage_ = isOpfElement(name, "package");
    if (self->rootIsPackage_) self->state_ = State::Package;
    return;
  }
  if (depth == 2 && self->rootIsPackage_) {
    ++self->packageChildren_;
    if (self->spineDepth_ == 0 && isOpfElement(name, "spine")) {
      self->spineDepth_ = 2;
      self->packageStep_ = 2 * self->packageChildren_;
      self->spineIdHash_ = hashString(attribute(atts, "id"));
    }
  }

  // ContentOpfParser's state machine (well-formed XML makes the metadata sub-states irrelevant here).
  if (self->state_ == State::Package) {
    if (isOpfElement(name, "metadata")) {
      self->state_ = State::Metadata;
    } else if (isOpfElement(name, "manifest")) {
      self->state_ = State::Manifest;
    } else if (isOpfElement(name, "spine")) {
      self->state_ = State::Spine;
    } else if (isOpfElement(name, "guide")) {
      self->state_ = State::Guide;
    }
    return;
  }
  if (self->state_ == State::Manifest && isOpfElement(name, "item")) {
    const char* id = attribute(atts, "id");
    if (!self->appendManifestId(fnv1a64(id ? id : ""))) {
      LOG_ERR("BFP", "Spine map: out of memory for manifest ids");
      self->fail(Status::NoMemory);
    }
    return;
  }
  if (self->state_ != State::Spine) return;

  // CrossInk creates a spine entry for every itemref in a spine whose idref is in the manifest.
  const bool isItemref = isOpfElement(name, "itemref");
  const char* idref = isItemref ? attribute(atts, "idref") : nullptr;
  const bool kept = idref && self->lookupManifestId(fnv1a64(idref));
  int16_t crossInkSpine = -1;
  if (kept) {
    if (self->crossInkSpineCount_ == INT16_MAX) {
      LOG_ERR("BFP", "Spine map: too many spine items");
      self->fail(Status::ParseError);
      return;
    }
    crossInkSpine = static_cast<int16_t>(self->crossInkSpineCount_++);
  }

  // CFI itemrefs are the itemref element children of the first <spine> only.
  if (self->spineDone_ || depth != self->spineDepth_ + 1) return;
  ++self->spineChildren_;
  if (!isItemref) return;
  SpineCfiItem item;
  item.itemStep = 2 * self->spineChildren_;
  item.idrefHash = hashString(idref);
  item.idHash = hashString(attribute(atts, "id"));
  item.crossInkSpine = crossInkSpine;
  if (!self->appendItem(item)) {
    LOG_ERR("BFP", "Spine map: too many itemrefs or out of memory");
    self->fail(Status::NoMemory);
    return;
  }
  // Edition fingerprint: every idref in order, NUL-separated.
  self->editionHash_ = fnv1a32(idref ? idref : "", idref ? strlen(idref) + 1 : 1, self->editionHash_);
}

void XMLCALL SpineCfiMapBuilder::onEnd(void* userData, const XML_Char* name) {
  auto* self = static_cast<SpineCfiMapBuilder*>(userData);
  if (self->status_ != Status::Ok) return;
  const uint32_t depth = self->depth_--;
  if (depth == self->spineDepth_ && !self->spineDone_) self->spineDone_ = true;
  switch (self->state_) {
    case State::Metadata:
      if (isOpfElement(name, "metadata")) self->state_ = State::Package;
      break;
    case State::Manifest:
      if (isOpfElement(name, "manifest")) self->state_ = State::Package;
      break;
    case State::Spine:
      if (isOpfElement(name, "spine")) self->state_ = State::Package;
      break;
    case State::Guide:
      if (isOpfElement(name, "guide")) self->state_ = State::Package;
      break;
    case State::Package:
      if (depth == 1) self->state_ = State::Start;
      break;
    case State::Start:
      break;
  }
}

}  // namespace bookfusion
