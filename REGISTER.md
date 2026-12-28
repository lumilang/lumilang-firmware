# The requirements register

`requirements.yml` defines the shape of the software, with the entries' text in `requirements/`. Code carries `@req <ID>`
markers back to it, and `tools/reqtrace.py` holds the link in both directions. Add or amend the requirement first, then
the code. The tool comes from the `lumilang-interfaces` submodule, so initialise that first.

```sh
python3 tools/reqtrace.py check              # holds entries and markers against each other
python3 tools/reqtrace.py map                # the whole matrix
python3 tools/reqtrace.py show DEV-6         # one requirement and its code
python3 tools/reqtrace.py impact DEV-6       # what to revisit if this requirement is retired
python3 tools/reqtrace.py cost               # measured penalties
python3 tools/reqtrace.py projects           # the projects, and where they couple
python3 tools/reqtrace.py project probe      # one project's whole constraint set
```

## Projects

This tree is several projects, and a constraint binds some of them and not others. The `projects:` block of the register
names each project once, and every requirement says which it binds. `projects: all` is written out where a constraint
binds everything, because that is a strong claim.

## Impact

`impact` is the point of the exercise: when a constraint stops being true, it names every region that exists only because
of it, so the code can shrink again.

## Directories

The `trees:` block classifies the top-level directories as `ships`, `supports`, `neither` or `unclear`, with the evidence
beside each. `python3 tools/treecheck.py show` prints it.
