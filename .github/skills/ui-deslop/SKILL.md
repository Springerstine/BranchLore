---
name: "ui-deslop"
description: "Use when building or reviewing any web page, landing page, app screen, dashboard, mockup, or marketing graphic, and before you ship it; use unslop with this skill for the copy."
---
# UI de-slop

Use this skill to find and replace common signs of generic, AI-generated visual design and UI copy. Load `unslop` for prose rules and `ux-laws` for design laws.

A tell is a signal, not an automatic fail. One em dash or one row of three columns with real content can be fine. Check whether the element carries specific, real content. Repeated tells together are a stronger signal. Statistics without a source or an example label always fail. False testimonials always fail.

## How to use

1. Read this skill before you start to design. Apply it while you design.
2. Run the scan commands on the source files (HTML, CSS, JSX, and SVG). If you have no source, work from the image.
3. Render the design to a PNG. Examine the PNG at full size and at the smallest size of use. On a web page, render desktop and mobile widths.
4. Read all rendered text, including text inside images and SVG files. Check each match against the rules below.
5. Correct each element that fails. Render the design again.
6. Complete the pre-ship review checklist. Run `unslop` on the copy.

## Tells

### 1. Emojis used as icons

**Why it reads as slop:** Emojis look different on each device and do not match the rest of the visual style. A mix of styles breaks the Law of Similarity. For prose, see `unslop` rule 18.

**Detect:** Search for emoji code points (scan 1). Look for matches in `h1` to `h6`, `button`, `nav`, `li`, and feature cards. Also check CSS `content` values and HTML entities. On the PNG, look for colorful emoji in headings, buttons, navigation, list bullets, and cards.

**Do instead:**

- Use one SVG icon set with the same stroke width, size, and corner style.
- Remove the icon if the text already gives the meaning.
- Add a text label to an icon if its meaning is unclear (Recognition over Recall).

### 2. Em dashes everywhere

**Why it reads as slop:** The same dash joins many unrelated thoughts in headings and UI copy. The reader must find the relation between the parts, which increases Cognitive Load. See `unslop` rule 13 for prose.

**Detect:** Count each "—" and each " - " used as a dash in the visible UI text (scans 2 and 2-count). Include dashes in HTML entities. Ignore CSS properties, class names, negative numbers, and hyphens in words. Read headings on the PNG for the same pattern.

**Do instead:**

- End the thought with a period and start a new sentence.
- Use a comma to join closely related parts.
- Use a colon before a list or an explanation, or put optional detail in parentheses.

### 3. Three icon cards in a row

**Why it reads as slop:** The template repeats an icon, a bold title, and one line of text three times, regardless of the content. Identical cards can make different functions look equally important and hide the main point (Von Restorff Effect, Law of Similarity).

**Detect:** Search for `grid-template-columns: repeat(3` and `grid-cols-3` (scan 3). Inspect the parent: do three sibling cards have the same icon, bold title, and one-line structure? The same layout can use flexbox; inspect those groups too. On the PNG, try to swap the cards. If the change does not matter and the text could describe another product, rewrite the section.

**Do instead:**

- Choose a layout that fits the content, such as a real screenshot with labels or a comparison table.
- Show a real process as steps with specific detail.
- Use fewer, stronger items, and give the most important item more space.

### 4. The word "quiet"

**Why it reads as slop:** Phrases such as "quiet luxury" and "quietly powerful" describe a mood. They do not say what the product does. See `unslop` rule 27.

**Detect:** Search without regard to case for `\bquiet(ly)?\b` (scan 4). Check the PNG, alt text, and image captions for the same word.

**Do instead:**

- Replace the phrase with a concrete, literal claim about a real function.
- If noise is an actual product property, report a sourced measurement or a specific behavior.
- Delete the phrase if you cannot replace it with a fact.

### 5. Pulsing green "live" or "online" dots

**Why it reads as slop:** A decorative dot suggests that the product has current activity. Motion attracts attention and competes with important actions (Von Restorff Effect). A dot without text forces the user to remember what its color means (Recognition over Recall).

**Detect:** Search for `@keyframes` names such as `pulse` and `ping`, and for `animate-ping` and `animate-pulse` (scan 5a). Find small green elements with `border-radius: 50%` or `rounded-full` (scan 5b). Check custom animation names and other green color values manually. Follow each status element to its data source. On the PNG, look for small green circles next to "live", "online", or an avatar.

**Do instead:**

- Show a status only when it is real and connected to data.
- Use a static label with text, such as "Connected", and add the time of the last update if it matters.
- Disable the animation when `prefers-reduced-motion: reduce` applies.
- Remove decorative status indicators.

### 6. "No clutter, no noise" copy

**Why it reads as slop:** Negation triplets and "Just X. No Y." describe an absence, not a function. The same copy can fit many products. See `unslop` rules 10, 27, and 32.

**Detect:** Search for `no \w+(,| and| or) no \w+` and `Just \w+\.` without regard to case (scans 6a and 6b). Scan 6a also finds short phrases with two words after "no". Read the PNG for groups of negative claims separated by periods.

**Do instead:**

- State what the product does and name the object or action.
- Replace a group of negative claims with one specific function.
- Keep a negative statement only when it gives a real limit or condition that the user needs.

### 7. Made-up stats

**Why it reads as slop:** Numbers such as "10,000+ teams", "99.9% uptime", and "3x faster" create trust without evidence. A polished design can make the reader overlook this problem (Aesthetic-Usability Effect).

**Detect:** Search for digits followed by %, x, +, or K/M on the same line as marketing words (scan 7). Check nearby lines and the PNG because a layout can put the number and its label in separate elements. For each number, find the source record.

**Do instead:**

- Use only sourced numbers, and cite the source where the reader can find it.
- Label example data clearly and visibly with the text "Example data".
- Remove the statistic if it has no source and is not labeled example data.

### 8. Endless bento box grids

**Why it reads as slop:** Repeated rounded tiles of different sizes make ordinary content look like a template. Enclosures imply meaningful groups (Law of Common Region). Too many enclosures increase Cognitive Load and conflict with the Law of Pragnanz.

**Detect:** Search for `grid-column: span`, `grid-row: span`, `col-span-*`, and `row-span-*` (scan 8). On the PNG, count the sections with many rounded tiles of mixed sizes. Check whether tile size reflects the importance or amount of content.

**Do instead:**

- Use a bento grid only when its tiles contain real, different content.
- Limit the bento grid to one section on the page.
- Use a table, a list, plain text, or a full-width screenshot in other sections.

### 9. Two-word sentences used for rhythm

**Why it reads as slop:** A series such as "Fast. Simple. Secure." creates rhythm without a specific claim. A fragment such as "Built different." leaves out the action or evidence. See `unslop` rules 32 and 33.

**Detect:** The pattern `(^|[.!?]\s)(\w+\s?\w*)\.(?=\s|$)` finds one-word and two-word sentences. It can skip the next sentence because it consumes the preceding period. Scan 9 finds three or more such sentences in a row, including text inside HTML tags. On the PNG, also look for single fragments in headings and for short sentences split across lines.

**Do instead:**

- Write a full sentence with a specific claim.
- Name what the product does, for whom, or under which condition.
- Keep short text for functional controls and labels, such as "Save changes".

### 10. Reviews or testimonials without full attribution

**Why it reads as slop:** A first name alone, a first name with an initial, or a first name with only a job title does not identify the person who made the claim.

**Detect:** Search for `blockquote`, `cite`, testimonial and review classes, names with initials, and dash attributions (scan 10). On the PNG, flag each quote with a first name and no surname, no company, and no photo or link. Check the record of permission for every quote. A scan cannot prove that a quote is real or that the person gave permission.

**Do instead:**

- Use only real, attributable quotes, and get each person's permission.
- Show the person's full name, role, and company, with a real photo or link when available.
- Remove the section if no such quotes exist.
- Mark placeholder testimonials visibly as "Example", and remove them before you ship.

### 11. Left-border accent callouts or cards

**Why it reads as slop:** The same thick colored left border and tinted background on every note or card gives all content the same emphasis. When every element stands out, none does (Von Restorff Effect). Different content that looks the same also weakens the Law of Similarity.

**Detect:** Search for `border-left` with a width of 2px to 6px and a background in the same CSS rule, or Tailwind `border-l-4` with a background class (scan 11). Check separate CSS rules, shared components, and `border-inline-start` as well. On the PNG, count the notes and cards with a colored left edge.

**Do instead:**

- Use a left accent only for one defined callout type, such as a warning.
- Use a heading, an icon from the chosen set, or a full border for other content.
- Use spacing to group ordinary content, and do not apply the accent to every card.

## Scan commands

Set `src` to the source folder or file. Review each match; some commands also find valid elements. Commands with `-P` need a ripgrep build with PCRE2.

```sh
src=./src

# 1
rg -n '[\p{Extended_Pictographic}\x{1F1E6}-\x{1F1FF}\x{20E3}]' "$src"
# 2
rg -n '—|&mdash;|&#8212;|&#x2014;|\\u2014|\s-\s' "$src"
# 3
rg -n 'grid-template-columns\s*:\s*repeat\(\s*3\s*,|(?:^|[^\w-])grid-cols-3(?:[^\w-]|$)' "$src"
# 4
rg -n -i '\bquiet(ly)?\b' "$src"
# 5a
rg -n -i '@keyframes\s+[\w-]*(?:pulse|ping|blink|breathe)[\w-]*|\banimate-(?:ping|pulse)\b' "$src"
# 5b
rg -n -i -U -P '\{(?=[^{}]*border-radius\s*:\s*(?:50%|9999?px))(?=[^{}]*(?:green|emerald|lime|#(?:22c55e|10b981|16a34a|34d399|4ade80|00ff00)\b))[^{}]*\}|<[a-z](?=[^>]*(?:\brounded-full\b|border-radius\s*:\s*50%))(?=[^>]*(?:green|emerald|lime|#(?:22c55e|10b981|16a34a|34d399|4ade80)\b))[^>]*>' "$src"
# 6a
rg -n -i '\bno\s+\w+(?:\s+\w+)?(?:,\s*(?:(?:and|or)\s+)?|\s+(?:and|or)\s+)no\s+\w+' "$src"
# 6b
rg -n -i '\bJust \w+\.' "$src"
# 7
rg -n -i -P '^(?=.*\b(?:teams|customers|users|companies|uptime|faster|saves?|saved|growth|trusted|businesses|revenue|conversion|productivity)\b).*\b\d[\d,.]*\s?(?:%|[x×+](?![\w])|[KM]\b)' "$src"
# 8
rg -n 'grid-(?:column|row)(?:-start|-end)?\s*:\s*[^;}{]*\bspan\s+\d|(?:gridColumn|gridRow)\s*:\s*["\x27\x60]span\s+\d|\b(?:col|row)-span-(?:\d+|full)\b' "$src"
# 9
rg -n -P '(?:^|(?<=[.!?]\s)|(?<=>))(?:\w+(?:\s+\w+)?\.\s+){2}\w+(?:\s+\w+)?\.(?=\s|$|<)' "$src"
# 10
rg -n -P '(?i:<(?:blockquote|cite)\b|class(?:Name)?\s*=\s*[\x22\x27][^"\x27]*(?:testimonial|review)[^"\x27]*["\x27])|\b[A-Z][a-z]+\s+[A-Z]\.(?=\s|<|,|$)|(?:—|–|&mdash;)\s*[A-Z][a-z]+\s*,' "$src"
# 11
rg -n -i -U -P '\{(?=[^{}]*border(?:-left|-inline-start)(?:-width)?\s*:\s*[2-6](?:\.\d+)?px)(?=[^{}]*\bbackground(?:-color)?\s*:)[^{}]*\}|<(?=[^>]*(?:\bborder-(?:l|s)-[2-6]\b|border-left\s*:\s*[2-6](?:\.\d+)?px))(?=[^>]*(?:\bbg-[\w\[\]#./-]+|background(?:-color)?\s*:))[a-z][^>]*>' "$src"

# 2-count: count dash occurrences across the source
rg -o --no-filename '—|&mdash;|&#8212;|&#x2014;|\\u2014|\s-\s' "$src" | wc -l

# Reduced motion: confirm that animated status styles honor this setting
rg -n 'prefers-reduced-motion|motion-reduce:|motion-safe:' "$src"
```

CSS split between several rules, encoded characters, and text inside images can escape these scans. Always complete the PNG check.

## Pre-ship review checklist

Answer yes or no to each item. Mark an item as not applicable only if the design does not contain that type of element. Fix each "no" before you ship.

1. [ ] **Emojis:** Are all interface icons free of emojis?
2. [ ] **Dashes:** Is the UI copy free of repeated em dashes and spaced hyphens used as dashes?
3. [ ] **Three-card rows:** Does each row of cards use a layout that fits its specific content?
4. [ ] **"Quiet":** Are "quiet" and "quietly" absent, except where they describe a literal property with evidence?
5. [ ] **Status dots:** Is each status indicator real, connected to data, and labeled with text?
6. [ ] **Negative copy:** Does the copy state what the product does instead of listing what it lacks?
7. [ ] **Statistics:** Does each statistic have a cited source or a visible "Example data" label?
8. [ ] **Bento grids:** Is there at most one bento section, with real and different content in each tile, or none?
9. [ ] **Short sentences:** Is the copy free of sequences of short sentences used only for rhythm?
10. [ ] **Testimonials:** Is each testimonial real and attributable, or is the testimonial section absent?
11. [ ] **Left borders:** Are left-border accents limited to a defined callout type?
12. [ ] **Real content:** Does the design contain specific, real content, with any example content clearly labeled?
13. [ ] **Consistent icons:** Do all icons come from one SVG icon set, if the design uses icons?
14. [ ] **Sourced numbers:** Did you verify every number against its cited source, including numbers inside images?
15. [ ] **Attributable quotes:** Does every quote show the full name, role, and company, with a record of permission?
16. [ ] **No placeholders:** Are all placeholder testimonials removed from the version to ship?
17. [ ] **Reduced motion:** Does all motion respect `prefers-reduced-motion`?
18. [ ] **Final review:** Did you scan the final source, examine the final PNG, and run `unslop` on the copy?

## See also

- `unslop`: copy rules.
- `ux-laws`: design laws.
