// The notebook's pages as pictures (canvas pages): what each view shows is filled in by the app (the structs below),
// drawn here without touching the app (on the worker thread). Landscape screens get two panes, upright ones one.
#pragma once

#include "core/canvas.h"
#include "core/keyboard.h"
#include "core/text.h"

#include <string>
#include <utility>
#include <vector>

namespace Notes
{
	using Prompts = std::vector<std::pair<std::string, std::string>>;  // key help: (key, label)

	struct Badge
	{
		Rgb         color;
		std::string letter;
	};

	Badge BadgeFor(int a_cat, const std::string& a_source, bool a_german);

	struct ListRow
	{
		bool        heading = false;  // a day heading (title only)
		Badge       badge;
		std::string title, sub;
		bool        pinned = false, future = false;
		int         entry = -1;  // its place in the list
	};

	// what the mouse can point at (Image::targets)
	enum Target
	{
		kTargetTab = 100,      // + filter tab
		kTargetBar = 200,      // + button of the list
		kTargetSearch = 210,   // the search field
		kTargetAction = 300,   // + action of an entry
		kTargetField = 400,    // + field of the editor (EditScene::field)
		kTargetCat = 500,      // + category
		kTargetCatLess = 520,  // the arrows of the category
		kTargetCatMore = 521,
		kTargetSetting = 600,  // + row
		kTargetLess = 700,     // + row: its arrows
		kTargetMore = 800,
		kTargetKey = 5000,     // + row * 100 + column of the keyboard on the screen
		kTargetEntry = 10000,  // + entry of the list
	};

	struct ListScene
	{
		std::string              header, count;
		std::vector<std::string> tabs;
		std::vector<uint32_t>    tabIcons;  // an icon instead of the tab's name (0: the name)
		int                      tab = 0;
		std::vector<ListRow>     rows;   // headings and entries
		int                      sel = -1;  // a row index (an entry), -1: the top bar
		int                      top = 0;   // first row shown (ListLayout tells what fits)
		std::vector<std::string> buttons;
		std::vector<uint32_t>    buttonIcons;  // an icon instead of the label (0: the label)
		int                      bar = -1;     // the top bar's selection: 0..3 a tab, 4.. a button; -1 none
		// the selected entry, or a hint
		std::string previewTitle, previewMeta, previewText;
		Rgb         previewColor = kStripe[3];
		std::string search;  // the search text ("" none)
		bool        searchTyping = false;
		std::size_t searchCursor = 0;
		std::string empty;  // shown when there are no rows
		Prompts     prompts;
	};

	struct ReadScene
	{
		std::string                                      header, headerRight;
		std::vector<std::pair<std::string, std::string>> meta;  // label, value
		std::string                                      text;
		int                                              scroll = 0;  // first line shown
		std::vector<std::string>                         actions;
		int                                              action = -1;  // -1: the action list is not active
		Rgb                                              color = kStripe[3];
		std::string                                      note;  // e.g. "written after this save"
		Prompts                                          prompts;
		// written by DrawRead: lines that fit, all lines (for scrolling)
	};

	struct EditScene
	{
		std::string              header, headerRight;
		std::string              titleLabel, catLabel, textLabel;
		std::string              title, text;
		std::vector<std::string> cats;
		int                      cat = 0;
		int                      field = 0;  // 0 title (and the categories beside it), 2 text, 3 save, 4 discard
		std::vector<std::string> buttons;    // save, discard
		bool                     typing = false;
		std::size_t              cursor = 0;  // in the typed field
		bool                     osk = false;  // the on-screen keyboard is shown
		std::string              fieldName;    // with it: the field being typed in
		Keyboard                 keyboard;
		std::string              spaceLabel, doneLabel;
		std::string              count;   // "212 Zeichen"
		std::string              status;  // the write-mode line
		bool                     statusWarn = false;
		Prompts                  prompts;
		std::string              promptsLeft;
	};

	struct SettingsScene
	{
		std::string                                      header;
		std::vector<std::pair<std::string, std::string>> rows;  // label, value
		int                                              sel = 0;
		std::string                                      note;
		Prompts                                          prompts;
	};

	struct MessageScene
	{
		std::string header, title, text;
		Prompts     prompts;
	};

	// sizes shared with the app (moving the cursor up and down needs the same wrapping as the picture)
	struct EditMetrics
	{
		float px = 22;     // text size in the text field
		int   textW = 600;  // width of the text inside the field
		float titlePx = 21;
		int   titleW = 400;
	};
	EditMetrics EditLayout(int a_w, int a_h, bool a_osk);
	// the list's rows: heights and the height they share
	struct ListMetrics
	{
		int rowH = 70, headH = 28, areaH = 400;
	};
	ListMetrics ListLayout(int a_w, int a_h);
	// lines of the reading view that fit, its text size and width
	struct ReadMetrics
	{
		float px = 23;
		int   textW = 800;
		int   lines = 10;
	};
	ReadMetrics ReadLayout(int a_w, int a_h);

	Image DrawList(const ListScene& a_s, int a_w, int a_h);
	Image DrawRead(const ReadScene& a_s, int a_w, int a_h);
	Image DrawEdit(const EditScene& a_s, int a_w, int a_h);
	Image DrawSettings(const SettingsScene& a_s, int a_w, int a_h);
	Image DrawMessage(const MessageScene& a_s, int a_w, int a_h);
}
