---
marp: true
theme: default
paginate: true
header: RayoMD
footer: Slides from Markdown
title: Slides from Markdown
author: RayoMD
---

<!-- _class: lead -->
<!-- _paginate: skip -->

# Slides from Markdown

A deck in **Marp's** Markdown, as PDF, PPTX or PNG

<!--
Welcome. Notes like this one go to the presenter's view of a PPTX
and are left out of the slides.
-->

---

## What a slide holds

- Paragraphs with *emphasis*, **strong text**, ~~corrections~~ and `inline code`
- Lists, to any depth
  - bulleted, numbered
    - or as tasks
- Links to [the project](https://github.com/Butterski/rayomd), to [slide 5](#5) and to [headings](#a-table)
- [x] Done
- [ ] Still to do

---

## Code in colour

```cpp
#include <rayomd/tiny_pdf.h>

int main() {
    std::string pdf;
    TinyPdf::PdfOptions options;
    options.slides = TinyPdf::SlideSyntax::Marp;   // or Auto
    return TinyPdf::BuildPdf("# Hello", options, pdf) ? 0 : 1;
}
```

---

## A table

| Format | Slides | Text on them   |  Size |
|--------|:------:|----------------|------:|
| PDF    |  yes   | selectable     | small |
| PPTX   |  yes   | editable       | small |
| PNG    |  yes   | an image a page | large |

---

![bg left:40%](assets/branding/rayomd.png)

## A picture beside the text

`![bg left:40%](picture.png)` gives the picture its part of the slide; the text keeps the rest.

1. Scaled to cover its part
2. Or `contain`ed in it
3. Or at a size of its own

---

## Formulas

The roots of $ax^2 + bx + c = 0$ are

$$x_{1,2} = \frac{-b \pm \sqrt{b^2 - 4ac}}{2a}$$

and $e^{i\pi} + 1 = 0$ needs no introduction.

---

## Quotes and alerts

> Markdown is intended to be as easy-to-read
> and easy-to-write as is feasible.

> [!TIP]
> Alerts keep the colours GitHub gives them.

---

## More than fits

- one
- two
- three
- four
- five
- six
- seven
- eight
- nine
- ten
- eleven
- twelve
- thirteen
- fourteen
- fifteen
- sixteen
- seventeen
- eighteen
- nineteen
- twenty
- twenty-one
- twenty-two
- twenty-three
- twenty-four
- twenty-five
- twenty-six
- twenty-seven
- twenty-eight
- twenty-nine
- thirty: a slide with more than fits is set smaller until it does

---

<!-- _class: invert -->

## A diagram on a dark slide

```mermaid
flowchart LR
    A[Markdown] --> B(RayoMD)
    B --> C[PDF]
    B --> D[PPTX]
    B --> E[PNG]
```

---

# Thank you

<!-- Questions, then the demo. -->
