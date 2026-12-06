#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace david {

class Document;

// One undoable step. The History window shows its name and icon.
class Action {
public:
  std::string name;
  const char* icon = "";
  // The animation frame the step was made on (set when pushed); undo and redo show that frame again.
  // -2: steps that change the frames themselves and put the active frame back on their own.
  int frame = -1;
  // Unique per pushed step (set by History::push): names the state right after this step
  uint64_t serial = 0;

  virtual ~Action() = default;
  virtual void undo(Document& doc) = 0;
  virtual void redo(Document& doc) = 0;
  virtual size_t bytes() const = 0;
};

class History {
public:
  void push(Document& doc, std::unique_ptr<Action> action);
  bool undo(Document& doc);
  bool redo(Document& doc);
  void goTo(Document& doc, int index);
  void clear();

  bool canUndo() const { return _index > 0; }
  bool canRedo() const { return _index < int(_steps.size()); }
  int index() const { return _index; }
  int count() const { return int(_steps.size()); }
  const Action& at(int i) const { return *_steps[i]; }

  // The clean index is the step the file was last saved at; -1 when that step was dropped
  void markClean() { _cleanIndex = _index; }
  bool isClean() const { return _cleanIndex == _index; }
  // Unsaved no matter the step (a document restored from an autosave)
  void markDirty() { _cleanIndex = -1; }
  // The current state, as an id that survives undo, redo and later steps (a background save remembers it)
  uint64_t state() const { return _index > 0 ? _steps[_index - 1]->serial : _baseSerial; }
  // Clean at the state `state()` gave, when it is still in the history
  void markCleanAt(uint64_t state);

  size_t bytes() const { return _bytes; }
  void setCap(size_t bytes) { _cap = bytes; }

private:
  std::vector<std::unique_ptr<Action>> _steps;
  int _index = 0;
  int _cleanIndex = 0;
  // The state before the first kept step: a new id after clear() or when old steps are dropped
  uint64_t _baseSerial = 0;
  size_t _bytes = 0;
  size_t _cap = size_t(512) << 20;
};

}
