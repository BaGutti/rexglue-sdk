/**
 * @file        tests/unit/hid/midi_input_test.cpp
 * @brief       The setting's text of the MIDI drum kits (hid.sdl.midi_drums)
 */

#include "rex_test.h"

#include "hid/sdl3/midi_input.h"

using namespace rex::hid::sdl3::midi;

REX_TEST_CASE("a MIDI kit's notes are General MIDI's until the setting says otherwise", "[hid]") {
  const NoteLanes notes = DefaultNoteLanes();
  CHECK(notes[38] == kRed);
  CHECK(notes[46] == kYellow);
  CHECK(notes[48] == kBlue);
  CHECK(notes[45] == kGreen);
  CHECK(notes[49] == kOrange);
  CHECK(notes[36] == kKick);
  CHECK(notes[44] == kNoLane);
  CHECK(ParseKits(" ; ;").empty());

  const auto kits = ParseKits("Kit A:45=blue,44=yellow,least=15;Kit B:off,38=none; Kit C ");
  REQUIRE(kits.size() == 3);
  CHECK((kits[0].input == "Kit A" && kits[0].on && kits[0].least == 15));
  CHECK((kits[0].lanes[45] == kBlue && kits[0].lanes[44] == kYellow));
  CHECK((!kits[1].on && kits[1].lanes[38] == kNoLane));
  CHECK((kits[2].input == "Kit C" && kits[2].on && kits[2].lanes == notes));
}

REX_TEST_CASE("a MIDI kit's text reads back as it was, and mistakes are left out", "[hid]") {
  const std::string text = KitsText(ParseKits("Kit A:45=blue,least=15;Kit B:off,38=none;Kit C"));
  CHECK(KitsText(ParseKits(text)) == text);

  const auto wrong = ParseKits("Kit:200=red,x=red,38=purple,=,45=,least=900,-3=red");
  REQUIRE(wrong.size() == 1);
  CHECK(wrong[0].lanes == DefaultNoteLanes());
  CHECK(wrong[0].least == 127);

  // The characters that part the text are taken from an input's name.
  Kit odd;
  odd.input = "USB: Midi;1";
  const auto read = ParseKits(KitsText({odd}));
  REQUIRE(read.size() == 1);
  CHECK(read[0].input == SettingName(odd.input));
}
