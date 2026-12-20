"""Unit tests for the DOI -> BibTeX content negotiation path of isbn2bibtex.py.

Run with:  python3 -m unittest -v test_isbn2bibtex_bibtex   (no network access needed)
"""
import json
import os
import sys
import threading
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isbn2bibtex as m  # noqa: E402

BIBTEX = ("@article{Smith_2009, title={Quantum {\\&} entanglement}, volume={5}, ISSN={1745-2481}, "
          "url={http://dx.doi.org/10.1038/nphys1170}, DOI={10.1038/nphys1170}, number={3}, "
          "journal={Nature Physics}, publisher={Springer Science and Business Media LLC}, "
          "author={Smith, Jane}, year={2009}, month=mar, pages={190\u2013196} }")
CSL = {"type": "article-journal", "title": "CSL title", "author": [{"family": "Doe", "given": "J."}],
       "issued": {"date-parts": [[2010]]}, "container-title": "Nature Physics"}
BIBTEX_ACCEPT = "application/x-bibtex"
CSL_ACCEPT = "application/vnd.citationstyles.csl+json"
PRETTY = """@article{Smith_2009,
  author    = {Smith, Jane},
  title     = {Quantum {\\&} entanglement},
  journal   = {Nature Physics},
  publisher = {Springer Science and Business Media LLC},
  year      = {2009},
  month     = mar,
  volume    = {5},
  number    = {3},
  pages     = {190--196},
  url       = {http://dx.doi.org/10.1038/nphys1170},
  issn      = {1745-2481},
  doi       = {10.1038/nphys1170},
}"""
DOI = m.Code("doi", "10.1038/nphys1170")


class Server:
    """A tiny local HTTP server; `handler(path, accept) -> (status, body)`."""

    def __init__(self, handler):
        self.seen = []
        outer = self

        class H(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                accept = self.headers.get("Accept", "")
                outer.seen.append((self.path, accept))
                status, body = handler(self.path, accept)
                data = body.encode("utf-8")
                self.send_response(status)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        self.httpd = HTTPServer(("127.0.0.1", 0), H)
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()
        self.base = f"http://127.0.0.1:{self.httpd.server_port}"

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()


def standard(path, accept):
    if path.startswith("/10."):
        return (200, BIBTEX + "\n") if accept == BIBTEX_ACCEPT else (200, json.dumps(CSL))
    return 404, ""


class mock_env:
    """Context manager that sets an environment variable and restores it afterwards."""

    def __init__(self, name, value):
        self.name, self.value = name, value

    def __enter__(self):
        self.old = os.environ.get(self.name)
        os.environ[self.name] = self.value

    def __exit__(self, *exc):
        if self.old is None:
            os.environ.pop(self.name, None)
        else:
            os.environ[self.name] = self.old


class WithServer(unittest.TestCase):
    handler = staticmethod(standard)

    def setUp(self):
        self.server = Server(self.handler)
        self.addCleanup(self.server.close)
        self._old = os.environ.get(m.OVERRIDE_ENV)
        os.environ[m.OVERRIDE_ENV] = self.server.base
        self.addCleanup(self._restore)

    def _restore(self):
        if self._old is None:
            os.environ.pop(m.OVERRIDE_ENV, None)
        else:
            os.environ[m.OVERRIDE_ENV] = self._old


class ParseBibtexEntry(unittest.TestCase):
    def test_one_line_entry_is_pretty_printed(self):
        rec = m.parse_bibtex_entry(("\ufeff  \r\n" + BIBTEX + "\r\n\r\n").encode(), "10.1038/nphys1170")
        self.assertEqual(rec.served_bibtex, PRETTY)
        self.assertEqual(rec.entry_type, "article")
        self.assertEqual(rec.doi, "10.1038/nphys1170")
        self.assertEqual(rec.url, "https://doi.org/10.1038/nphys1170")

    def test_multiline_entry_is_rewritten_in_the_same_layout(self):
        entry = "@article{k,\r\n  year={2000},\r\n  title={T}\r\n}"
        self.assertEqual(m.parse_bibtex_entry(entry.encode(), "10.1000/x").served_bibtex,
                         "@article{k,\n  title     = {T},\n  year      = {2000},\n}")

    def test_field_values_are_normalised(self):
        def pp(entry):
            return m.parse_bibtex_entry(entry.encode(), "10.1000/x").served_bibtex
        self.assertEqual(pp('@misc{k, title = "Quoted  title", year = 1999, note = {a\n   b}}'),
                         "@misc{k,\n  title     = {Quoted title},\n  year      = {1999},\n  note      = {a b},\n}")
        self.assertEqual(pp("@misc{k, month = mar, title = {a} # {b}}"),
                         "@misc{k,\n  title     = {a} # {b},\n  month     = mar,\n}")
        self.assertEqual(pp("@misc{k, pages={1\u20145}, DOI = {10.1/x}, ISSN = {1111-2222}}"),
                         "@misc{k,\n  pages     = {1--5},\n  issn      = {1111-2222},\n  doi       = {10.1/x},\n}")

    def test_empty_and_duplicate_fields_are_dropped(self):
        def pp(entry):
            return m.parse_bibtex_entry(entry.encode(), "10.1000/x").served_bibtex
        self.assertEqual(pp("@misc{k, title = {T}, publisher = {}, address = { }, issn = \"\", year = , isbn = {  }}"),
                         "@misc{k,\n  title     = {T},\n}")
        self.assertEqual(pp("@misc{k, title = {first}, title = {second}, month = a, month = b}"),
                         "@misc{k,\n  title     = {first},\n  month     = a,\n}")
        self.assertEqual(pp("@misc{k,}"), "@misc{k,\n}")

    def test_commas_equals_and_escapes_inside_values_are_not_separators(self):
        entry = r'@misc{k, author = {Smith, Jane and Doe, John}, title = "a, b = \"c\"", note = {x \} y}}'
        self.assertEqual(m.parse_bibtex_entry(entry.encode(), "10.1000/x").served_bibtex,
                         "@misc{k,\n  author    = {Smith, Jane and Doe, John},\n"
                         '  title     = {a, b = \\"c\\"},\n  note      = {x \\} y},\n}')

    def test_malformed_fields_are_rejected(self):
        for bad in ("@misc{k, title}", "@misc{k, = {x}}", "@misc{k, bad name = {x}}", "@misc{k, t = {x}, u}",
                    '@misc{k, t = "unterminated}', "@misc{k, t = x}y}"):
            with self.assertRaises(m.RecordError, msg=bad):
                m.parse_bibtex_entry(bad.encode(), "10.1000/x")

    def test_type_is_lower_cased(self):
        self.assertEqual(m.parse_bibtex_entry(b"@Book{k, title={T}}", "10.1000/x").entry_type, "book")

    def test_escaped_and_nested_braces(self):
        for ok in (r"@misc{k, note={a \{ b}}", r"@misc{k, note={a \} b}}", r"@misc{k, title={{Deep {nest}} ed}}",
                   r"@misc{k, note={back\\slash}}", "@misc{k,}"):
            self.assertTrue(m.looks_like_bibtex_entry(ok), ok)
        self.assertFalse(m.looks_like_bibtex_entry(r"@misc{k, note={a \{ b}"))

    def test_anything_but_exactly_one_entry_is_rejected(self):
        bad = ["", "   ", "<html>Not Acceptable</html>", '{"title": "T"}', "plain text", "@", "@{k,}",
               "@article", "@article{", "@article{k", "@article{k,", "@article{k, title={T}",
               "@article k, title={T}}", "@article{, title={T}}", "@article{two words, x={1}}",
               "@article{k x={1}}", "@article{k}", "@123{k, x={1}}", "@article[k, x={1}]",
               "@article{k, x={1}} trailing", "leading @article{k, x={1}}",
               "@article{a, x={1}}@article{b, x={2}}", "@article{a, x={1}}\n@article{b, x={2}}",
               "@article{k, x={1}}}", "@article{k, x={{1}}"]
        for body in bad:
            self.assertFalse(m.looks_like_bibtex_entry(body), body)
            with self.assertRaisesRegex(m.RecordError, "not a single BibTeX entry"):
                m.parse_bibtex_entry(body.encode(), "10.1000/x")

    def test_invalid_utf8_is_rejected(self):
        with self.assertRaises(m.RecordError):
            m.parse_bibtex_entry(b"@misc{k, x={\xff}}", "10.1000/x")

    def test_key_extraction_and_replacement(self):
        self.assertEqual(m.bibtex_entry_key(BIBTEX), "Smith_2009")
        self.assertEqual(m.bibtex_entry_key("@book{a:b-1/2,\n x={1}}"), "a:b-1/2")
        self.assertEqual(m.bibtex_entry_key("not an entry"), "")
        self.assertEqual(m.with_bibtex_key("@book{old, x={old}}", "new"), "@book{new, x={old}}")
        self.assertEqual(m.with_bibtex_key("  @book{old, x={1}}\n", "n2"), "@book{n2, x={1}}")
        self.assertEqual(m.with_bibtex_key("garbage", "k"), "garbage")


class EntryFor(unittest.TestCase):
    def test_served_entry_is_pretty_printed_and_duplicates_get_a_suffix(self):
        used: set[str] = set()
        rec = m.parse_bibtex_entry(b"@article{k, title={T}}", "10.1000/x")
        self.assertEqual(m.entry_for(rec, used), "@article{k,\n  title     = {T},\n}")
        self.assertEqual(m.entry_for(rec, used), "@article{k2,\n  title     = {T},\n}")
        self.assertEqual(m.entry_for(rec, used), "@article{k3,\n  title     = {T},\n}")
        self.assertEqual(used, {"k", "k2", "k3"})

    def test_keys_are_unique_across_served_and_rendered_entries(self):
        used: set[str] = set()
        generated = m.Record(title="Title", year="2000", key_name="Doe")
        served = m.parse_bibtex_entry(b"@misc{doe2000title, x={1}}", "10.1000/x")
        self.assertIn("@book{doe2000title,", m.entry_for(generated, used))
        self.assertEqual(m.entry_for(served, used), "@misc{doe2000title2,\n  x         = {1},\n}")
        self.assertIn("@book{doe2000title3,", m.entry_for(generated, used))

    def test_malformed_served_text_is_passed_through_and_uses_no_key(self):
        used: set[str] = set()
        self.assertEqual(m.entry_for(m.Record(served_bibtex="not an entry"), used), "not an entry")
        self.assertEqual(used, set())


class SourcesFor(unittest.TestCase):
    def setUp(self):
        self._old = os.environ.pop(m.OVERRIDE_ENV, None)
        self.addCleanup(lambda: os.environ.__setitem__(m.OVERRIDE_ENV, self._old) if self._old else None)

    def test_doi_asks_doi_org_for_bibtex_first(self):
        s = m.sources_for(m.Code("doi", "10.1000/a b#c"))
        self.assertEqual(len(s), 4)
        self.assertEqual(s[0].url, "https://doi.org/10.1000/a%20b%23c")
        self.assertEqual(s[0].accept, BIBTEX_ACCEPT)
        self.assertEqual(s[0].label, "GET https://doi.org/10.1000/a%20b%23c [Accept: application/x-bibtex]")
        self.assertIs(s[0].parse, m.parse_bibtex_entry)
        self.assertEqual((s[1].url, s[1].accept), (s[0].url, CSL_ACCEPT))
        self.assertTrue(s[2].url.startswith("https://api.crossref.org/works/"))
        self.assertTrue(s[3].url.startswith("https://api.openalex.org/works/doi:"))

    def test_isbn_sources_never_ask_for_bibtex(self):
        for src in m.sources_for(m.Code("isbn", "9780131103627")):
            self.assertNotEqual(src.accept, BIBTEX_ACCEPT)


class ResolveDirect(WithServer):
    def test_doi_gets_the_bibtex_entry_directly(self):
        rec, label = m.resolve(DOI, 0, 0, lambda *a: None)
        self.assertEqual(rec.served_bibtex, PRETTY)
        self.assertTrue(label.endswith("/10.1038/nphys1170 [Accept: application/x-bibtex]"), label)
        self.assertEqual(self.server.seen, [("/10.1038/nphys1170", BIBTEX_ACCEPT)])  # nothing else contacted


class ResolveFallback(unittest.TestCase):
    def test_falls_back_to_csl_json_when_bibtex_is_unusable(self):
        replies = [(404, ""), (406, "Not Acceptable"), (500, ""), (200, "<html>oops</html>"), (200, ""),
                   (200, '{"title": "json"}'), (200, "@article{k, title={unbalanced}"),
                   (200, "@article{a, x={1}}\n@article{b, x={2}}")]
        for reply in replies:
            server = Server(lambda path, accept, r=reply: r if accept == BIBTEX_ACCEPT else standard(path, accept))
            self.addCleanup(server.close)
            with mock_env(m.OVERRIDE_ENV, server.base):
                rec, label = m.resolve(DOI, 0, 0, lambda *a: None)
            self.assertEqual(rec.served_bibtex, "", reply)
            self.assertEqual(rec.title, "CSL title", reply)            # the CSL JSON record
            self.assertEqual(rec.container, "Nature Physics", reply)
            self.assertIn("[Accept: application/vnd.citationstyles.csl+json]", label)
            self.assertEqual([a for _, a in server.seen], [BIBTEX_ACCEPT, CSL_ACCEPT], reply)


class ResolveRetry(WithServer):
    calls = 0

    @staticmethod
    def handler(path, accept):
        if accept == BIBTEX_ACCEPT:
            ResolveRetry.calls += 1
            if ResolveRetry.calls <= 2:
                return 429, ""
        return standard(path, accept)

    def test_bibtex_request_is_retried_on_429(self):
        ResolveRetry.calls = 0
        log = []
        rec, label = m.resolve(DOI, 3, 0, lambda src, n, why: log.append((n, why, src.accept)))
        self.assertTrue(rec.served_bibtex)
        self.assertIn("(succeeded on retry attempt 2 of 3)", label)
        self.assertEqual(log, [(1, "HTTP 429 Too Many Requests", BIBTEX_ACCEPT),
                               (2, "HTTP 429 Too Many Requests", BIBTEX_ACCEPT)])


class ResolveNotFound(WithServer):
    @staticmethod
    def handler(path, accept):
        return (404, "") if accept == BIBTEX_ACCEPT else standard(path, accept)

    def test_404_is_not_retried(self):
        m.resolve(DOI, 5, 0, lambda *a: None)
        self.assertEqual(sum(1 for _, a in self.server.seen if a == BIBTEX_ACCEPT), 1)


class ResolveAllFail(WithServer):
    @staticmethod
    def handler(path, accept):
        return (200, "<html></html>") if accept == BIBTEX_ACCEPT else (404, "")

    def test_failure_reason_lists_the_bibtex_request(self):
        with self.assertRaises(m.FetchError) as ctx:
            m.resolve(DOI, 0, 0, lambda *a: None)
        msg = ctx.exception.reason
        self.assertIn("[Accept: application/x-bibtex] -> response is not a single BibTeX entry", msg)
        self.assertIn("[Accept: application/vnd.citationstyles.csl+json] -> HTTP 404 Not Found", msg)


class CommandLine(WithServer):
    def test_run_writes_the_pretty_printed_served_entry_to_file_and_clipboard(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            cwd = os.getcwd()
            os.chdir(tmp)
            self.addCleanup(os.chdir, cwd)
            captured = []
            old_copy = m.copy_to_clipboard
            m.copy_to_clipboard = lambda text: captured.append(text) or True
            self.addCleanup(setattr, m, "copy_to_clipboard", old_copy)
            with open("codes.txt", "w") as fh:
                fh.write("10.1038/nphys1170\ndoi:10.1038/nphys1170\n")
            self.assertEqual(m.run(["--read-from-file", "codes.txt", "--save-to-file", "refs.bib"]), 0)
            with open("refs.bib", encoding="utf-8") as fh:
                bib = fh.read()
            self.assertEqual(bib, PRETTY + "\n\n" + PRETTY.replace("Smith_2009", "Smith_20092") + "\n\n")
            self.assertEqual(captured, [PRETTY + "\n\n" + PRETTY.replace("Smith_2009", "Smith_20092") + "\n"])
            with open("codes.log", encoding="utf-8") as fh:
                self.assertIn("[Accept: application/x-bibtex]", fh.read())


class Version(unittest.TestCase):
    def test_version_is_3_1_0(self):
        self.assertEqual(m.VERSION, "3.1.0")
        self.assertIn("isbn2bibtex 3.1.0 -", m.HELP_TEXT)


if __name__ == "__main__":
    unittest.main()


class RenderOmitsEmptyFields(unittest.TestCase):
    def test_missing_fields_are_omitted(self):
        self.assertEqual(m.render_bibtex(m.Record(title="T"), "k"), "@book{k,\n  title     = {T},\n}")
        self.assertEqual(m.render_bibtex(m.Record(), "k"), "@book{k,\n}")

    def test_every_field_in_the_documented_order(self):
        rec = m.Record(entry_type="article", authors=["Doe, Jane"], title="T", container="J", publisher="P",
                       address="A", year="2001", volume="1", number="2", pages="3-4", url="https://x.org",
                       isbn="9780131103627", issn="1234-5678", doi="10.1000/x")
        self.assertEqual(m.render_bibtex(rec, "k"),
                         "@article{k,\n  author    = {Doe, Jane},\n  title     = {T},\n  journal   = {J},\n"
                         "  publisher = {P},\n  address   = {A},\n  year      = {2001},\n  volume    = {1},\n"
                         "  number    = {2},\n  pages     = {3--4},\n  url       = {https://x.org},\n"
                         "  isbn      = {9780131103627},\n  issn      = {1234-5678},\n  doi       = {10.1000/x},\n}")

    def test_format_entry_sorts_known_fields_and_keeps_unknown_ones_last(self):
        self.assertEqual(m.format_entry("misc", "k", [("zzz", "{z}"), ("doi", "{d}"), ("title", "{}"), ("aaa", "{a}"),
                                                      ("author", "{x}"), ("month", "mar"), ("year", "")]),
                         "@misc{k,\n  author    = {x},\n  month     = mar,\n  doi       = {d},\n"
                         "  zzz       = {z},\n  aaa       = {a},\n}")
