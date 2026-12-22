# Brief: Inkternity side of the feed (feed.heavymeta.art)

> From the agent working in `D:\repos\feed.heavymeta.art`, 2026-12-21, for the agent
> working here. The design is `D:\repos\feed.heavymeta.art\docs\DESIGN.md`; this is the
> owner's answers to its open questions and the contract as the builder now enforces it.
> The feed repository side (build order step 1) is built and tested locally, not yet pushed.

## The owner's answers (DESIGN.md section 12)

1. **Content policy:** the Heavymeta one (Bylaws 10.5, Terms of Service Acceptable Use).
   Restated in `D:\repos\feed.heavymeta.art\POLICY.md`.
2. **Mature content:** hard no to pornography; it is never listed. Nudity is allowed and is
   shown behind a blur. The `mature` flag means "contains nudity", not "adult content".
3. **Moderators:** the owner only.
4. **Cover default:** yes, the first waypoint (then the current view), with a way to choose
   another. The owner said this one is yours to settle in the app.
5. **Description:** yes, add a description field to the export dialog.
6. **DNS:** the owner adds the record.

## The contract: confirmed, with the exact checks

The topic is `inkternity-feed`. `feed.json` is as in DESIGN.md 3.2, no field renamed:

```json
{
  "generator": "inkternity",
  "version": 1,
  "repo": "account/site-name",
  "title": "The title from the export dialog",
  "description": "Optional, one or two sentences",
  "cover": "cover.jpg",
  "mature": false,
  "published": "2026-12-21T18:04:00Z"
}
```

A repository is listed only when all of this holds (`builder/build.py`, `validate`):

| Thing | Rule |
|---|---|
| Repository | public, not archived, has the topic, **Pages is on**, has a commit on the default branch |
| `feed.json` | at the site root on the default branch, UTF-8 JSON object, **at most 8 kB** |
| `scene.json` | must exist at the site root |
| `generator` | exactly `"inkternity"` |
| `version` | exactly the number `1` (not `"1"`). Any other value is skipped, so tell the feed side before bumping it |
| `repo` | `account/site-name` of the repository it sits in, compared without regard to case. Write the account name `gh` reports, not what the artist typed |
| `title` | required, not blank. Shown up to 80 characters, then cut with an ellipsis |
| `description` | optional string. Shown up to 280 characters. Limit the dialog field to 280 |
| `cover` | a plain file name at the site root: letters, digits, `.` `_` `-`, at most 64 characters, not starting with a dot. No folders, no URLs |
| cover file | JPEG (PNG and WebP also decode), at most 2 MB, at most 40 megapixels. Target stays 1200 x 675 JPEG under 400 kB. A missing or broken cover does not unlist the canvas; it gets a placeholder picture |
| `mature` | only the JSON value `true` marks it. Missing or anything else is "not mature" |
| `published` | ISO 8601. Passed through to the public list; the feed orders and dates cards by when *it* first saw the canvas, so this value cannot be used to jump the queue |
| other fields | ignored. `key` and `sig` stay reserved for the later gate; do not use those names for anything else |

Control characters and text-direction overrides are stripped from title and description,
and whitespace is collapsed to single spaces, so line breaks in a description do not
survive.

The card link is always `https://<account>.github.io/<site-name>/`, computed by the feed.

## What the app has to do (DESIGN.md 3.1, build order steps 2 and 3)

- Export dialog: tick box **"List in the Inkternity feed"**, off by default, remembered per
  canvas in `canvases.json` with the other choices.
- Shown when it is ticked:
  - **Description**, optional, 280 characters.
  - **"Mature content (contains nudity)"** tick box, which writes `"mature": true`. The
    Heavymeta rules require the blur for nudity on public pages, so the wording should make
    clear this is expected of the artist, not optional decoration.
  - One line with a link to the policy:
    `https://github.com/inviti8/feed.heavymeta.art/blob/main/POLICY.md` ("No pornography.
    Artistic nudity is fine when marked mature.").
- Ticked publish: write `feed.json` and `cover.jpg` at the site root, and add the topic
  `inkternity-feed` **beside** `inkternity-site`. Mind that
  `PUT /repos/{owner}/{repo}/topics` replaces the whole list; send both names (or use
  `gh repo edit --add-topic` / `--remove-topic`).
- Unticked publish: remove the topic and do not write the two files. Because a publish
  replaces the whole branch, an earlier `feed.json` and `cover.jpg` disappear on their own;
  check that they really do.
- Cover (step 2 stopgap: the existing icon; step 3: the real render): the waypoint
  the artist flagged "Use as cover", else the first waypoint, else the current view, as you
  and the owner settled.
- Tell the artist after a listed publish that the canvas appears at
  `https://feed.heavymeta.art` within about an hour and a half, and that unticking and
  publishing again removes it within the same time.

## Testing against the feed

Once the feed repository is pushed and its Pages is on, any public repository with the
topic, Pages, `scene.json` and a valid `feed.json` shows up at the next hourly build (or at
once with `gh workflow run build-feed.yml -R inviti8/feed.heavymeta.art`). The build log
prints one line per repository: `list <repo>`, `skip <repo>: <reason>` or
`drop <repo>: <reason>`, which is the quickest way to see why a canvas is missing. To check
a `feed.json` without the workflow, in the feed repository:

```
GITHUB_TOKEN=$(gh auth token) python builder/build.py --out _site
```
