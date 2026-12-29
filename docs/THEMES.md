# Imported themes

Hanabi declares eleven colours per theme and derives everything else, so
an editor theme can't come across whole. This page says what the import
reads, what it does with the gaps, and what it leaves behind. Settings >
Appearance shows the same report for the theme you're actually wearing,
because that's where you'll be when a colour looks wrong.

## Bringing one in

Settings > Appearance > Imported themes takes a VS Code theme file or a
theme Hanabi exported. Dropping a `*-color-theme.json` or a
`*.hanabi-theme.json` anywhere on the window does the same thing, and the
hover says so before you let go. A plain `.json` only becomes a theme
while Settings is open or through the Import button: dropped on a
conversation, far more of those are something you want an agent to read.
A file chosen in the attachment picker keeps the attachment path.

The reader forgives what themes in the wild actually carry: comments,
trailing commas, short hex, an alpha byte, and a theme that includes
another one beside it. A translucent surface composites over the canvas
it would have drawn on. A translucent ink keeps its hue, and a fully
transparent colour counts as absent, since plenty of themes turn the
focus border off that way.

## Where the eleven come from

| Slot | First choice in the file |
|---|---|
| Canvas | `editor.background` |
| Surface | `sideBar.background` |
| Your bubble | `editor.selectionBackground` |
| Agent bubble | `editorWidget.background` |
| Accent | `focusBorder`, then `button.background` |
| Highlight | the `keyword` token |
| Success | `gitDecoration.addedResourceForeground`, then the terminal green |
| Warning | `editorWarning.foreground` |
| Danger | `editorError.foreground` |
| Text | `editor.foreground` |
| Muted | `descriptionForeground`, then the comment token |

Each slot has a few more keys behind its first choice. When none of them
is in the file, a surface derives from the canvas and a status colour
comes from Night or Day, and the report names which. Every ink is then
corrected for the ground it draws on, so a theme whose text sits under
4.5:1 on its own canvas still draws readable prose here. That correction
is the one place an imported theme can look a little firmer than it does
in the editor.

## What doesn't come across

The rest of the editor colours, token rules beyond keyword and comment,
semantic token colours, and italic or bold token styles. Code colours
derive from the accent, so syntax won't match the editor exactly. The
report counts these from your file rather than reciting a list.

Hanabi doesn't browse a public catalog or open extension archives. You
bring a theme file; it doesn't go shopping for one. An imported theme is
also an app theme for now, not a per-thread or per-machine one.

## Getting one out

Export current writes `<name>.hanabi-theme.json` with the eleven slots
and the report that came with them, so a danger colour Hanabi filled in
doesn't turn into something the first file said. A filed preset exports
too. Its 26 filed surface roles can't travel in eleven slots, and the
export says that; rails and bubbles land close rather than identical
when it comes back in.

Imported themes ride in a settings export, since a choice that names one
means nothing on a Mac that hasn't got it.
