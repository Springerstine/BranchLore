---
name: "unslop"
description: "Use when editing any prose (reports, plans, memos, docs, summaries, PR or commit text) to cut AI writing tells while keeping meaning and tone. For text that must sound like a specific person, use writing-in-voice first; this is the general-purpose rule list."
---
# Unslop

Edit text to remove AI patterns. Scan for the patterns below, then rewrite. Preserve meaning and match the intended tone. Never drop a fact, number, or citation while editing.

Rule numbers are stable ids that other skills cite. A removed rule leaves a gap.

## Content
3. **Superficial -ing phrases.** "highlighting...", "ensuring...", "reflecting...", "showcasing...", "fostering...". Delete or expand with real sources.
5. **Vague attributions.** "Experts believe", "Industry reports suggest", "Some critics argue". Name the source or delete.

## Language
7. **AI vocabulary.** Additionally, crucial, delve, enduring, enhance, fostering, garner, interplay, intricate, landscape (abstract), pivotal, showcase, tapestry (abstract), testament, underscore, vibrant. Replace with plain words.
8. **Fancy ways to say "is".** "serves as", "stands as", "boasts", "features". Say "is" or "has".
9. **"Not just X, but Y."** State the point directly instead.
10. **Rule of three.** Don't force ideas into groups of three. Use the natural number.
11. **Synonym cycling.** Protagonist, main character, central figure, hero all in one paragraph. Pick one, repeat it.
12. **False ranges.** "from X to Y" where X and Y aren't on a meaningful scale. List topics directly.

## Style
13. **Em dash overuse.** Avoid em dashes. Use periods or commas. If a thought needs separation, end the sentence or use a comma. (If a house style or voice sample uses dashes, follow it.)
14. **Colon overuse.** Colons are fine before a list or example, not as mid-sentence connectors. Let the point stand on its own.
15. **Boldface overuse.** Don't bold every proper noun or acronym.
16. **Inline-header lists.** The tell is a bold label and colon that restates the line: "**Performance:** Performance improved...". Convert those to prose. A bold lead-in that ends in a period, names the item, and is followed by genuinely new detail is fine.
17. **Title case headings.** Use sentence case.
18. **Decorative emojis.** Remove from headings and bullets.
19. **Curly quotes.** Use straight quotes.

## Communication artifacts
20. **Chatbot phrases.** "I hope this helps!", "Let me know if...", "Of course!", "Certainly!". Remove.
22. **Sycophantic tone.** "Great question! You're absolutely right!" Respond directly.

## Filler
23. **Filler phrases.** "In order to" becomes "To". "Due to the fact that" becomes "Because". Delete "It is important to note that".
24. **Excessive hedging.** "could potentially possibly be argued that it might" becomes "may". (Keep real uncertainty labels such as BELIEVED or UNKNOWN. Those are evidence labels, not hedges.)
25. **Generic conclusions.** "The future looks bright." State specific plans or facts.

## Jargon
26. **Abstract metaphor nouns.** Substrate, wedge, vector (for "way"), locus, vantage, nexus, primitive as a noun, harness as a metaphor, surface as in "API surface", bedrock, scaffolding as a metaphor, modality, paradigm, gold-plating, ratchet as a metaphor, endgame, north star, flywheel. Pick the concrete word.

## Plain speech
27. **Say what it does, not how it feels.** Name the mechanism or a number. If a sentence could appear unchanged in another project's docs, it says nothing about this one. Cut it.
28. **Shorten or split dense sentences.** One idea per sentence.
29. **Active voice.** Name the actor: "the compiler validates queries", not "queries are validated". Passive is fine only when the actor is unknown or doesn't matter.
30. **Cut adverbs, or use a stronger verb.** "significantly improves" becomes the measured delta.
31. **Prefer the plain word.** "utilize" and "leverage" become "use", "facilitate" becomes "help", "numerous" becomes "many".
32. **Mannered prose.** Aphorisms, rhetorical fragments, personified things, figurative verbs. Say what you mean.
33. **Over-compression.** Dropped articles, verbless fragments, arrows, and abbreviations that make the reader decode. Write whole sentences.

(Rules 1, 2, 4, 6, and 21 are unused in the source; numbering is kept so citations stay stable.)

## See also
- `ui-deslop`: common AI-generated tells in UI and visual design.

## Attribution and license
Ported from pstack by Lauren Tan (GitHub: poteto), https://github.com/cursor/plugins/tree/main/pstack, plugin version 0.15.36, commit ae5650febf4320793844c12c4adaa937f417f8da. Changes: made tool-neutral (no Cursor model slugs, commands, or paths), and added this company's approval, sending, money, and untrusted-content rules. Distributed under the MIT License:

MIT License

Copyright (c) 2026 Lauren Tan

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
