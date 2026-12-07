# Design guideline sources

The rules use original Mitten wording. The links below pin the reviewed documents. Each project's README identifies its root MIT license, which includes associated documentation. The reviewed files carry no separate terms.

| Reference | Contribution |
| --- | --- |
| [github/TUIKit](https://github.com/github/TUIKit/blob/a9dfd045077519bd94d5a3e5be621314202a0548/docs/foundations.md) | Adapted Typography, Layout, Icons and Animations for the reading and comparing rules, monochrome outcome cues, fixed spinner width and width budgeting. |
| [primer/primitives](https://github.com/primer/primitives/blob/c69c03777f705fc25d89aa941e162cb51c6e2a06/DESIGN_TOKENS_GUIDE.md) | Adapted Core Rule, Color Pairings and Typography for choosing roles by meaning, centralizing raw attributes and pairing foreground with background. |
| [pageton/tui-design-skill](https://github.com/pageton/tui-design-skill/blob/03e76c06caa83f5c1c606cf28d46b92f6e129ef0/skills/tui-design/SKILL.md) | Consulted its observable verification criteria for the minimum-size layout check and monochrome review. The supported size comes from Mitten. |

Mitten supplies the picker/detail split and stacked fields (commit `4c49c7e`), the prompt separator and echo responsibilities (PR #98), and visible-action confirmation (PR #92). Form markers, activity helpers, role names, span composition and palette fallbacks come from the [TUI reference and its implementation links](tui.md). The minimum column gap and spacing before list sections come from review of the session switcher. The criteria for introducing a role are project policy.

When a UI change resolves a problem that can recur in another view, revise the closest rule and record its source here if adapted. Keep screen-specific behavior in the TUI reference. Merge overlapping rules and remove rules that no longer decide between implementations.

## Upstream notices

The following license texts are reproduced verbatim.

### github/TUIKit

[Upstream license](https://github.com/github/TUIKit/blob/a9dfd045077519bd94d5a3e5be621314202a0548/LICENSE)

```text
MIT License

Copyright GitHub, Inc.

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

```

### primer/primitives

[Upstream license](https://github.com/primer/primitives/blob/c69c03777f705fc25d89aa941e162cb51c6e2a06/LICENSE)

```text
The MIT License (MIT)

Copyright (c) 2018 GitHub Inc.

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

```

### pageton/tui-design-skill

[Upstream license](https://github.com/pageton/tui-design-skill/blob/03e76c06caa83f5c1c606cf28d46b92f6e129ef0/LICENSE)

```text
MIT License

Copyright (c) 2026 pageton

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

```
