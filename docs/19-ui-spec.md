# 19 — UI spec (the user's own words)

**Why this file exists.** This spec was dictated by the person using the app, describing what they had asked
for in an earlier session and what is wrong now. It was lost once — the migration went several rounds
without it and rebuilt panes that contradicted it. It is written down here, in their words, so that cannot
happen again.

**Status: current.** Not a plan, not a proposal — a requirements list. Where a Qt pane disagrees with this
file, the pane is wrong.

---

## Instruments tab

### 1. The instrument field block
* Instrument **name / source / GM patch** go on the **left** side of the pane.
* On the **right** side put **Kind** and its switch (the Drum ⇄ Melodic toggle).
* Change that label from **"Kind"** to **"Type"** — *"type makes more sense"*.
* **Remove the "Assigned Samples" section** from here; it moves to the keyboard / sample-details area (item 4).

### 2. Envelope pane
* **Move it to the TOP** of the pane stack.
* There are **squares drawn around the knobs** — *"let's lose those"*.
* There **is** an ADSR label under each value. **Put the ADSR labels ABOVE the knobs** instead.
* **Reduce the size of the ADSR envelope view** on the right, and **keep open space** for options still to
  be added. The open space is a requirement, not waste.

### 3. Keyboard pane
* **Move it ABOVE the sample view.**
* **The keyboard is broken — it does not look like a keyboard.** Specifically: *"the black keys are
  extending to the bottom"*. They must not; a black key is short, occupying only the upper part of the key
  bed.
* *"I'm not sure what the green lines are."* If they are velocity, then velocity must read clearly:
  **a press deeper into the key gives a HIGHER velocity** (*"higher = lighter velocity"*).
* The keys must **show the SAMPLE NUMBER** for the sample assigned to them (see item 4).

### 4. Sample list and Sample View
* The **sample list moves out of the left column and into the Sample View** pane.
* New shape of that pane: **left column = the sample list**; the **highlighted sample is the one the
  instrument uses**. **Right column = a much smaller waveform view** than today.
* **Clicking a sample in the list selects it.** The **keyboard then shows that sample's NUMBER** on every key
  it is assigned to.
* For FF7, an instrument's sample is assigned to the **whole keyboard**: *"in FF7 I'm not sure if you can use
  multiple samples in an instrument outside of a drum. So we should just treat the sample assigned to the
  entire keyboard."* So: **one assigned sample covering all keys, with its number drawn on the keys.**
* The assignment numbers matter because they *"will be majorly important in FF8 and 9"* — keep the data path
  able to express a per-key-range assignment later, but **do not build that UI yet**. **UPDATE 2026-10-18:**
  the per-key-range UI now exists — the Instruments tab's KEY MAP section edits FF8/FF9 key-split regions and
  FF7's twelve-record drum kit, and EFFECT DESTINATIONS shows where each value lives per output driver. See
  [docs/81](81-instrument-standard.md); this item's "not yet" is historical, not current.
* The click-to-change-the-cursor idea the user floated is **not required**; the important part is the number
  display.

### 5. Sample Details
* **Remove it.** *"It's basically just a repeat of what's in the Samples tab."*

---

## MML tab

The view is *"looking good so far"*, with two refinements.

### 1. Edit mode must not look like a different program
* Clicking **Edit** currently changes the entire layout into something that reads like a text file. It should
  **keep the view exactly the same**, and instead put a **red outline around the whole pane** to signify that
  you can edit things.
* If an edit **does not parse**, the pane's **outline should flash**, and a **status message at the bottom**
  should state **"invalid MML"**.

### 2. Clicking the MML should drive the song
* In **non-edit mode**, clicking **any part of the MML** should make the music **jump to that point in the
  song**.
* The **`#track` headers** behave like channels:
  * **left-click** → **mute / unmute** that track;
  * **middle-click** → **solo** that track;
  * **right-click** → **all tracks back to unmuted**.

---

## General rules the user has stated, outside this spec

* **No emoji in the product.** (The transport buttons were Unicode media glyphs; they are words now.)
* **Pausing and stopping must let the reverb ring out.** *"when you pause or stop I am not hearing the reverb
  ring out. Instead everything goes instantly silent. Then when unpausing I can hear the rest of the ring
  out."* And the framing that settles the design: *"We're not building an SPU emulator here, we're building a
  true sequencer that just kinda sounds like the real thing, which means we're not limited to hardware
  limitations."*
* **An instrument's own release must ring out too**, not only the reverb.
* **Import/export belong in the File menu**, not as status-bar buttons.
* **There should be no Windows title bar.** File / Edit menus, plus a **View** menu; the rest of the top bar
  is a **drag area to move the window**.
* **The song file list belongs in the Songs tab**, not as a column that is always visible on the left.
* The app **must stay portable to other operating systems**.
* The toolkit choice was constrained to something **free for open-source apps**.
