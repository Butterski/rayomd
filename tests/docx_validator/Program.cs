// SPDX-License-Identifier: Apache-2.0

// Validates each DOCX and PPTX given against the Open XML SDK's schemas and semantic constraints of
// Microsoft 365 (the newest file format version it knows). Exit 0 when every file opens and has no
// error, else 1, each error printed with its part and XPath.

using DocumentFormat.OpenXml;
using DocumentFormat.OpenXml.Packaging;
using DocumentFormat.OpenXml.Validation;

int failures = 0;
foreach (var path in args) {
    try {
        using OpenXmlPackage document = path.EndsWith(".pptx", StringComparison.OrdinalIgnoreCase)
            ? PresentationDocument.Open(path, false) : WordprocessingDocument.Open(path, false);
        var errors = new OpenXmlValidator(FileFormatVersions.Microsoft365).Validate(document).ToList();
        Console.WriteLine($"{path}: {errors.Count} error(s)");
        foreach (var error in errors.Take(50)) {
            Console.WriteLine($"  {error.ErrorType} {error.Part?.Uri} {error.Path?.XPath}: {error.Description}");
        }
        if (errors.Count != 0) failures++;
    } catch (Exception exception) {
        Console.WriteLine($"{path}: cannot open: {exception.Message}");
        failures++;
    }
}
return failures == 0 && args.Length != 0 ? 0 : 1;
