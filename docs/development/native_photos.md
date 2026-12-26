# Photos in documents

RayoMD shows a JPEG as its camera meant it, upright, in every format, and with `--image-dpi` reduces it to the pixels
its place on the page needs. Both work on the file's DCT coefficients: the full-size picture never exists, there is no
colour conversion and no image library.

This file is the engineering contract. Keep it accurate when the JPEG units, the options or the writers' pictures
change.

## Guarantees

- **A photo is upright**: EXIF's orientation, 1 to 8, is applied in a PDF, DOCX, ODT, PPTX and on PNG pages, as readers
  and browsers apply it to the files of an EPUB or an HTML page. `tests/verify_cli.py` holds the PNG page of each
  orientation to that of the upright picture.
- **Turning loses nothing** in a PDF, a PPTX and on PNG pages, where the file goes in byte for byte and a matrix or a frame
  turns it, nor in a DOCX or an ODT where the mirrored edges are whole MCUs (8 or 16 pixels), Cb and Cr share their divisors, none
  is above 255, and an MCU has at most ten blocks, as cameras write: the bytes are those of `jpegtran -perfect
  -optimize`. Any other picture is encoded again with the divisors of its file, none finer than quality 95's, and keeps
  about its size.
- **Nothing moves**: a reduced photo stands where and as large as the whole one would. With and without `--image-dpi`
  the operators of a PDF's pages are the same, but for the numbers of the images.
- **A reduced photo is libjpeg-turbo's**: each pixel is the mean of the area it covers, and the encoder writes the bytes
  that libjpeg-turbo writes for the same samples at quality 85 (4:2:0, integer DCT, optimal Huffman codes).
- **The output depends on the input alone**: the arithmetic is integers, in C++, SSE2 or AVX2, and photos made on helper
  threads, taken from the image cache or from the process's cache of images are the same bytes. What a build may decode is
  charged before any cache is asked.
- **Other documents do not change**: without a turned JPEG and without the option every output is what it was.

## Options

`--image-dpi[=N]`, `PdfOptions::imageDpi`: 96 to 600 pixels an inch, alone 150; 0, the default, leaves the pixels alone.
It applies to a PDF, DOCX, PPTX, ODT, EPUB and HTML, from both command lines, in batches, books, decks and `--serve`.
PNG pages have the resolution of `--dpi`, and ignore it. The orientation has no option.

## The size a photo needs

`PhotoFitter` (`src/core/photo_fit.h`) works the size out as the writers place pictures: 96 pixels to the inch, or an
`<img>`'s `width` and `height`, fitted to the room; then `N / 72` pixels a point, rounded up. The room is

- a page's text, for a PDF, a DOCX and an ODT, and for a photo of a URL, which is fetched once, whatever size it is given;
- the same, but at least 552 points wide (46 em, the widest a page sets its text) for an EPUB and an HTML page;
- the slide, for a picture of a deck; a background covers it (`kCoversRoom`), and one with a size of its own keeps its
  pixels (`kKeepsPixels`), as it may reach past the slide.

A photo that needs more than nine tenths of its pixels a side stays, as does one whose new file would be no smaller. A
photo shown at several sizes is written once for each, until the document has the whole file, which then serves the
places after it; so it does once the reduced ones take what the file does. Any other file is written once.

## How it works

1. **Orientation** (`image_info.cpp`): read in the walk over the segments that finds the frame's size, entry by entry
   in EXIF's first directory. It follows no other offset.
2. **PDF and PNG pages** (`ImageRegistry::AsShown` in `tiny_pdf.cpp`): the JPEG is an image of its own, and what the page
   shows is a form XObject of 47 bytes around it, `q w 0 0 h 0 0 cm A B C D E F cm /ImN Do Q`, as an SVG's. The renderers do
   not know. A reduced photo has one too, of the size it had: that keeps its place.
3. **PPTX** (`AppendTurn`): the frame's `rot` and `flipH`; a background's crop turns with it.
4. **DOCX and ODT**: the file is turned (`TurnPhoto`). LibreOffice misplaces an inline picture whose frame is turned by a
   quarter.
5. **The turn** (`TurnLevels` in `raster/jpeg_encode.cpp`): blocks change places, coefficients rows for columns, odd
   frequencies along a mirrored side their sign. The symbols are made once, four bytes each, counted, and written when
   their codes are known. Of a block only the coefficients that are not 0 are read: which those are the decoder noted.
6. **Reducing** (`PlaneScaler` in `raster/plane_scale.h`): the inverse DCT and the mean over an output pixel are both
   linear, so one small matrix a row of blocks and one a column take a block to the few pixels it touches. Down the
   picture first: what the blocks of a column add to a row of pixels is summed as eight frequencies, and goes along the
   row once, when all of it is there. Chrominance goes to half the size whatever its sampling was; mirrored sides are
   plans read backwards.
7. **Reading** (`raster/jpeg_bits.h`, `raster/jpeg.cpp`): the scan's bytes come without the zeros stuffed after 0xFF, a
   window at a time that always has the next MCU, so a refill of the bit register asks nothing. A look of 10 bits gives up
   to two coefficients, their zeros and an end of block; in a scan of fewer than 500 blocks one, whose tables are made sooner. An entry that takes more than its block has is taken again a
   symbol at a time. A progressive file's scans know from 64 bits a block which coefficients are there: a scan that refines
   them goes from one to the next, and the DCs lie apart.
8. **What is kept** of a file that is written anew: the ICC profile, as phones write Display P3. Its EXIF goes, and with
   it the place where the photo was taken; what phones append after the picture (gain maps, depth) goes too. A file that
   goes in as it is keeps all of it.
9. **Helpers** (`PhotoFitter::FitAhead`): the photos a document shows as blocks are reduced in their order on the
   process's helper threads while it is laid out, and turned for a DOCX or an ODT from the first that has to be. Photos
   that wait to be taken hold at most 48 MiB and a few more; past that the helpers leave until one is taken. Helpers that
   have no photo of their own read one with others (`PhotoTarget::crew`), where its restart markers say where rows of MCUs
   begin, as iPhones write them: sixteen parts, whose sums for a row of pixels that two of them share are added. Sums of
   integers: the bytes are those of one thread.

Each writer asks `PhotoFitter::Reduce` with the file's own key. Only a photo that is reduced gets another, with its size in
it: a file that stays whole is the one, by the same key, of builds without the option.

Results of 32,768 pixels and more are kept in the image cache (`LoadCachedPicture`) by the SHA-256 of the file, the
target's size, a turned one by a size of 0. A reduced one is there only if it is smaller than its file. A change of the
encoder's or the scaler's output needs another `photo 3` in `PhotoFitter::Make`.

## Limits

| Case | What happens |
|---|---|
| CMYK, arithmetic coding, 12 bits, lossless, more than 2^28 pixels, RGB samples that only the names of the components tell | as before: not turned by a DOCX or an ODT, not reduced |
| A progressive file, or one that is turned, of more than 256 MiB of coefficients (89 megapixels at 4:2:0) | not reduced; not turned without loss |
| What a turn takes besides its coefficients | four bytes for each that is not 0 |
| A progressive file that visits its coefficients more than 8 times (libjpeg's does about 4) | not reduced, not turned in a DOCX or an ODT |
| Decoding: past 32 pixels a byte of a file the first time, and every further size of it, 2^30 pixels a build. Cameras write 2 to 25 pixels a byte: any number of their photos is free | the photos after them stay as they are, and are counted (`BuildResult::photosLeft`, a warning) |
| 256 MiB of pictures in a DOCX or an ODT | counted by the files' own sizes, so a turned photo takes no other picture's room; what does not fit is its alt text, as before |
| A photo that takes twice its file when it is turned | goes in as its file is, counted |
| A photo in a list, a quote or a table's cell | reduced to the page's text width, not the narrower column's: some more pixels than N |
| A sequential file that codes a component in two scans | not reduced, not turned in a DOCX or an ODT |
| A new encoding of more than 2^26 pixels | not made |
| PNG, GIF, WebP | never reduced |
| JPEGs inside an SVG | neither turned nor reduced |
| A theme's logo | never reduced; in an EPUB and an HTML page as the file is, elsewhere upright |

A photo that cannot be reduced or turned is never lost: its file goes in as it did before.

## Checking a change

- Core check 167 (`tests/photo_tests.inc`): the encoder's and the turn's bytes against libjpeg-turbo 2.1.5's and
  `jpegtran`'s; all orientations by their pixels, with whole and with cut edges; sizes; every vector form (the
  scaler's, the encoder's DCT and division, the kernels) against its C++ one; the scaler's means against the decoder's
  pixels for every sampling, progressive files and files of three scans; one photo of noise as a baseline file, a
  progressive one and one with restart markers read by four threads; 3,000 damaged files; and pairs of builds in one
  process, documents, formats and options in every order, with and without a folder of kept photos, against builds
  where nothing is kept (`CheckPairs`).
- `tests/verify_cli.py` (`verify_photos`): every orientation in every format, sizes, page operators, options, and the image cache filled by the formats in either order.
- Fuzz targets `photo` and `jpeg`.
- Speed: ten photos of 12 megapixels (25 MB) to 150 pixels an inch take 0.37 s on one core of a Ryzen 5 PRO 4650GE
  (2026-12-26), about 37 ms each with the export; `djpeg -scale 1/4 | cjpeg -optimize` of libjpeg-turbo 0.51 s
  ([performance.md](performance.md)).
