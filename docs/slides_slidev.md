---
theme: default
title: Slides from Slidev's Markdown
author: RayoMD
transition: slide-left
layout: cover
background: assets/branding/rayomd.png
---

# Slides from Slidev's Markdown

Every built-in layout once

<!--
The last comment of a slide is its note.
-->

---
layout: intro
---

# Introduction

Text beside nothing, centred down

<Toc minDepth="1" maxDepth="1" />

---

# The default layout

<v-clicks>

- Components are left out, what they hold stays
- <v-click>All steps of an animation are shown</v-click>
- [Back to the start](/1), or <Link to="4" title="on to slide 4" />

</v-clicks>

---
layout: center
class: text-center
---

# In the middle

both ways

---
layout: section
---

# A section

---
layout: statement
---

# A statement

---
layout: fact
---

# 100 %
of slides are rectangles

---
layout: quote
---

# "Slides are for talking, not for reading"
Somebody who talks

---
layout: two-cols
---

# Left

The left column has what stands before `::right::`.

- one
- two

::right::

# Right

```ts {2|3-4}
const slides = parse(markdown)
for (const slide of slides) {
    render(slide)
}
```

---
layout: two-cols-header
---

# Over both columns

::left::

The left column, with a formula

$$ {1|all}
\int_0^1 x^2\,dx = \frac{1}{3}
$$

::right::

The right column

| Key | Value |
|-----|-------|
| a   | 1     |
| b   | 2     |

::bottom::

At the foot of the slide

---
layout: image
image: assets/branding/rayomd.png
backgroundSize: contain
imageForeground: dark
---

# A picture behind the text

---
layout: image-left
image: assets/branding/rayomd.png
---

# A picture on the left

And text on the right

---
layout: image-right
image: assets/branding/rayomd.png
---

# A picture on the right

And text on the left

---

```yaml
layout: none
```

# No layout, no padding

---
layout: iframe-right
url: https://sli.dev
---

# An embedded page

Its address is shown where the page would be

---
layout: end
---
