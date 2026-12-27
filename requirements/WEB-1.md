# WEB-1 — The installer is found from the site's own pages, and only the development site stays unlisted

## need

A person who wants LumiLang on a board starts at the website and must find the installer there. The development site offers
builds nobody has released; a visitor who lands on it by search would install one without knowing. Its address is kept off
links and search engines. That keeps casual visitors away and is no protection of its content.

## accepts

- the installer on lumilang.ai opens from a visible link on the home page, on a computer and on a phone (`scripts/test-install.mjs` in lumilang-web)
- the root of the development site reveals neither the installer nor its path, and its robots file allows only the public board pages under `/boards/` (WEB-38), which never name that path (`tools/test_mksite.py`)
- the development installer is reachable only at its unlisted path
- the installer page asks search engines not to index it, on both sites, until its listing is decided

## note

Until 2026-12-26 this entry kept every installer unlisted; the home page now links it. Open: whether search engines may index the
installer on lumilang.ai. The page carries `noindex` today.
