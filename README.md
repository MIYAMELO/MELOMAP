# MELOMAP :: OSC

**A cyberpunk-themed OSC-to-parameter mapper for VCV Rack 2**

Route incoming OSC (Open Sound Control) messages to any parameter in your VCV Rack patch. Organize your mappings with folders, monitor live OSC traffic, and control everything from external apps, hardware controllers, or DAWs.

---

## Table of Contents

- [Quick Start](#quick-start)
- [Features](#features)
  - [Receiving OSC Messages](#receiving-osc-messages)
  - [Creating and Managing Entries](#creating-and-managing-entries)
  - [Folders](#folders)
  - [Mapping OSC to Parameters](#mapping-osc-to-parameters)
  - [Value Slider](#value-slider)
  - [Edit Mode](#edit-mode)
  - [Multi-Select](#multi-select)
  - [Search](#search)
  - [OSC Monitor](#osc-monitor)
  - [Save, Load, and Export](#save-load-and-export)
  - [Context Menus](#context-menus)
- [Troubleshooting](#troubleshooting)
- [Authors](#authors)

---

## Quick Start

Get up and running in under a minute:

1. **Add the module** to your VCV Rack patch (right-click the rack background, search for "MELOMAP").

2. **Set your IP and port.** The IP address field (default `127.0.0.1`) and port field (default `9000`) are in the upper-left corner of the module. Change these to match your OSC source.

3. **Start receiving.** Click the **Receive** button. It turns green when active.

4. **Create an OSC entry.** Click **New Entry** and type the OSC address path you want to listen to (e.g. `/fader/1`). Press **Enter** to confirm.

5. **Map it to a parameter.** Click **Map**, then click the entry you just created, then click any knob, slider, or button on another module in your patch. The parameter name appears in green next to the entry.

6. **Send OSC from your source.** Any OSC messages sent to the configured address on the matching path will now control that parameter in real time.

---

## Features

### Receiving OSC Messages

The module listens for incoming UDP-based OSC messages.

| Field | Location | Default | Description |
|-------|----------|---------|-------------|
| **IP Address** | Upper-left | `127.0.0.1` | The network address to listen on. Use `127.0.0.1` for local traffic. |
| **Port** | Next to IP | `9000` | UDP port to listen on. Must be between 1024 and 65535. |

- Click the **Receive** button to start or stop the listener. The button turns **green** when active.
- If you change the IP or port while receiving, the listener automatically restarts with the new settings.
- Supported OSC argument types: **float**, **int32**, and **string**.

---

### Creating and Managing Entries

Each entry represents a single OSC address path that you want to listen to and route to a VCV Rack parameter.

**Creating a new entry:**

1. Click **New Entry**.
2. Type the OSC path (e.g. `/volume`, `/fx/reverb/mix`).
3. Press **Enter** to create or **Escape** to cancel.

The new entry appears in the current folder.

**Renaming an entry:**

Right-click the entry and select **Rename**. Edit the path and press **Enter**.

**Deleting an entry:**

- In **Edit mode**, click the **X** button on the entry's row, or
- Right-click the entry and select **Remove entry**.

**Duplicate OSC paths** are supported -- you can create multiple entries with the same OSC address to route a single OSC message to multiple parameters (one-to-many routing).

---

### Folders

Folders let you organize your OSC entries into groups.

**Creating a folder:**

1. Click **New Fldr**.
2. Type a name and press **Enter**.

**Navigating folders:**

- **Click a folder** in the list to open it.
- The **breadcrumb bar** at the top shows your current location (e.g. `/ > Synths > Pads`). Click any segment to jump directly to that folder.
- Click the **UP** button (left side of the breadcrumb bar) to go up one level.

**Moving items into folders:**

Right-click an entry or folder and select **Move to...** from the context menu. A submenu lists all available folders with their full paths (e.g. `/ Drums / Kicks`). You can also move items to the root level by selecting **/ (Root)**.

**Deleting a folder:**

Deleting a folder also removes all of its contents (entries and sub-folders).

---

### Mapping OSC to Parameters

Mapping connects an OSC address path to a specific knob, slider, button, or other parameter on any module in your patch.

**How to map:**

1. Click the **Map** button (it lights up cyan).
2. Click the OSC entry you want to map.
3. Hover over any module in your patch -- the target module highlights.
4. Click the parameter (knob, slider, switch) you want to control.
5. The mapped parameter name appears in **green** next to the entry.

**Visual indicators:**

| Color | Meaning |
|-------|---------|
| Cyan entry text | Entry is mapped to a parameter |
| Yellow entry text | Entry is not yet mapped |
| Green parameter name | Successfully mapped target parameter |
| "(deleted)" in pink | The target module was removed from the patch |

**Clearing a mapping:**

- In Edit mode, click the **CLR** button on the entry's row.
- Or right-click the entry and select **Clear mapping**.

**Re-mapping:**

Simply enter Map mode again, click the entry, and click a different parameter. The old mapping is replaced.

---

### Value Slider

Each entry has a small value slider showing the current OSC value (0.00 to 1.00).

- **Drag left/right** on the slider to manually adjust the value.
- **Double-click** the slider to reset to 0.50.
- Tick marks appear at 25%, 50%, and 75% for visual reference.
- A white cursor line shows the current position.
- The slider glows when being dragged.

Incoming OSC float values automatically update this slider in real time.

---

### Edit Mode

Click the **Edit** button to toggle Edit mode.

Edit mode enables:

- **Checkboxes** on the left side of each entry for multi-select.
- **CLR button** -- clears the mapping for that entry (keeps the entry, removes the parameter link).
- **X button** -- deletes the entry entirely.
- **Drag reordering** -- click and drag an entry's path area vertically to reorder it within the current folder. Drag an entry onto a folder to move it inside that folder.

---

### Multi-Select

Select multiple entries at once to perform bulk actions.

**How to select:**

1. Enable **Edit mode** (click the Edit button).
2. **Click a checkbox** to select/deselect an individual entry.
3. **Shift + click** a checkbox to select a range from the last clicked checkbox to the current one.

Selected entries are highlighted with a yellow background and a yellow left bar.

**Bulk actions (via right-click context menu):**

When multiple items are selected and you right-click on one of the selected items:

- **Remove selected (N)** -- deletes all selected entries and folders.
- **Move selected (N) to...** -- moves all selected items to a chosen folder.
- **Clear mappings (N)** -- clears mappings on all selected entries.

The context menu header shows **(N selected)** to confirm how many items will be affected.

---

### Search

The search field is located below the buttons on the left side (placeholder text: "Search Mappings...").

- **Live filtering** -- results update as you type.
- **Case-insensitive** -- "volume" matches "Volume", "/OSC/VOLUME", etc.
- **Searches across all folders** -- not just the current folder.
- **Matches against:**
  - OSC address paths
  - Mapped parameter names
  - Folder names

Clear the search field to return to normal folder navigation.

> **Note:** Drag reordering is disabled while a search filter is active.

---

### OSC Monitor

The OSC Monitor shows all incoming OSC messages in real time, regardless of whether they match any entry.

**Opening the monitor:**

Click the **OSC-Mon** button. Click it again (or press **Escape**, or click **Close**) to dismiss.

**Monitor features:**

- Displays the **last 50 incoming messages** (oldest messages are discarded).
- Each message row shows:
  - **OSC address** (e.g. `/fader/1`) in cyan
  - **Mini value slider** for float arguments (visual bar from 0 to 1)
  - **Argument values** in yellow
- **Connection info** at the top shows the current IP:Port and receiving status.
- **Scroll** with the mouse wheel to browse the message history.
- **Clear** button removes all logged messages.
- **Close** button (or Escape) closes the dialog.

> Messages are not accumulated beyond 50 -- the monitor uses a rolling buffer to avoid memory buildup.

---

### Save, Load, and Export

Your entire OSC configuration (entries, folders, mappings, IP, and port) can be saved to and loaded from JSON files.

| Button | Action |
|--------|--------|
| **Export** | Always opens a "Save As" file dialog. Creates a new JSON file. |
| **Save** | If a config file was previously loaded or exported, it overwrites that file silently. Otherwise, behaves like Export. |
| **Load** | Opens a file dialog to select a JSON configuration file. Replaces the current configuration. |

**What gets saved:**

- All OSC entries and their paths
- All folder structures (names, nesting)
- All parameter mappings (target module and parameter IDs)
- Current values
- IP address and port settings

A confirmation dialog appears after a successful save or export.

---

### Context Menus

**Right-click on an entry:**

| Option | Description |
|--------|-------------|
| Rename | Edit the OSC path |
| Clear mapping | Remove the parameter link (keep the entry) |
| Move to... | Move the entry to a different folder |
| Remove entry | Delete the entry |

**Right-click on a folder:**

| Option | Description |
|--------|-------------|
| Open folder | Navigate into the folder |
| Rename folder | Change the folder name |
| Move to... | Move the folder to a different parent folder |
| Remove folder | Delete the folder and all its contents |

**Right-click on the module background** (VCV Rack standard context menu):

| Option | Description |
|--------|-------------|
| Clear all mappings | Removes all parameter mappings (keeps entries) |
| Remove all entries | Deletes every entry and folder |

**Multi-select context menu:**

When multiple items are selected and you right-click one of the selected items, the menu adapts to show bulk actions (e.g. "Remove selected (5)", "Move selected (5) to...", "Clear mappings (5)").

---

## Troubleshooting

### I'm not receiving any OSC messages

1. **Is the Receive button active?** It should be **green**. Click it to toggle.
2. **Check your IP address.** Use `127.0.0.1` if both VCV Rack and your OSC source are on the same computer. Use your machine's LAN IP (e.g. `192.168.1.x`) if sending from another device.
3. **Check the port number.** Make sure it matches the port your OSC source is sending to. The port must be between 1024 and 65535.
4. **Firewall.** Make sure your operating system's firewall isn't blocking UDP traffic on that port.
5. **Is another app using the port?** Only one application can listen on a given port at a time. Close other apps that might be using the same port (other DAWs, OSC tools, etc.).
6. **Use the OSC Monitor** (click **OSC-Mon**) to verify whether messages are actually arriving. If messages appear in the monitor but aren't controlling parameters, check your entry paths and mappings.

### How do I see incoming OSC messages?

Click the **OSC-Mon** button to open the OSC Monitor. It displays a live, scrollable list of all incoming OSC messages with their addresses and values, regardless of whether they match any configured entry.

### How can I save my configuration?

- Click **Save** to save to the current file (or open a Save dialog if no file was loaded).
- Click **Export** to always create a new file via a Save dialog.
- Click **Load** to restore a previously saved configuration.

Configurations are saved as JSON files that include all entries, folders, mappings, and connection settings.

### A mapped parameter shows "(deleted)"

This means the target module was removed from your patch. The entry still exists, but the mapping is broken. You can:
- **Re-map** the entry to a new parameter by entering Map mode.
- **Clear the mapping** by right-clicking the entry and selecting "Clear mapping" (or using the CLR button in Edit mode).
- **Delete the entry** if it's no longer needed.

### My entries are gone after restarting VCV Rack

The module saves its state with the patch. Make sure you save your VCV Rack patch (Ctrl/Cmd + S). For portable configurations that can be shared or backed up independently of the patch, use the **Export** button to save to a JSON file.

### OSC messages are arriving but a parameter isn't responding

- Verify the OSC path in your entry exactly matches the address your source is sending (paths are case-sensitive in OSC).
- Check that the entry is **mapped** (the parameter name should appear in green). If the text is yellow, the entry isn't mapped yet.
- Make sure the incoming value is a **float between 0.0 and 1.0**. The module maps this range to the parameter's full range.

---

## Authors

Created by [MIYAMELO](https://miyamelo.ch): [Melo (Melody Chua)](https://chua.ch) and MIYA.

Inspired by [OSC'elot](https://github.com/The-Modular-Mind/oscelot) by The Modular Mind and [MIDI-CAT](https://github.com/stoermelder/vcvrack-packone) by stoermelder.

---

*Built for [VCV Rack 2](https://vcvrack.com)*
