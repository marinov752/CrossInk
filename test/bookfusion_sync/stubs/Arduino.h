#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Minimal Arduino String for headers that include <Arduino.h> (PersistableStore,
// ObfuscationUtils). Nothing in the BookFusionSync tests relies on its behaviour.
class String : public std::string {
 public:
  using std::string::string;
  String() = default;
  String(const std::string& value) : std::string(value) {}
  bool isEmpty() const { return empty(); }
};
