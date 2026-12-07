"""Cross-process interop of OpenRTM-aist RTCs written in Ruby and .NET (on
librtmc) with RTCs of OpenRTM-aist (C++) and OpenRTM-aist-Python, and
rtshell against the Ruby and .NET RTCs.

    run.py --out DIR [--langs ruby,dotnet] [--cxx-examples DIR]
           [--python-openrtm DIR --python-path PATH] [--ruby DIR] [--dotnet DIR]
           [--rtshell-path PATH] [--naming CMD] [--port N]
           [--only SCENARIO]... [--pair A:B]... [--no-rtshell]
           [--log-level LEVEL]

The RTCs are the examples of each language:

- cxx: the example executables of OpenRTM-aist (ConsoleInComp...) in
  --cxx-examples, as installed by its build with EXAMPLES_ENABLE=ON
  (share/openrtm-2.1/components/c++/examples under the prefix)
- python: the examples of OpenRTM-aist-Python (--python-openrtm, a checkout),
  run with PYTHONPATH --python-path (an ORB, and the stubs of the IDL of
  OpenRTM-aist-Python and of the SimpleService example)
- ruby: examples/ of rustorb/openrtm-aist-ruby (--ruby, a checkout with
  its extension compiled), run with RUBYLIB as in the environment (rustorb's
  Ruby mapping) plus its lib
- dotnet: the example programs of rustorb/openrtm-aist-dotnet (--dotnet, a
  checkout built with "dotnet build -c Release"); RTMC_DIR and OPENRTM_DIR
  (or RTMC_LIBRARY) and RUSTORB_FFI_LIBRARY come from the environment

Scenarios (each starts RTC A and RTC B of an example in two processes,
connects their ports, activates both (connect.py, run with the Python of
--python-path) and checks what B prints):

- simpleio: ConsoleIn -> ConsoleOut (TimedLong)
- seqio: SeqOut -> SeqIn (ten ports of basic types and sequences)
- simpleservice: MyServiceConsumer (B) calls MyServiceProvider (A)

Each runs for every pair of languages (A, B) in which at least one is in
--langs (the languages under test); a language whose RTCs are not given
is left out. Then rtshell (rtls, rtcat, rtconf, rtcon, rtact, rtdeact, rtdis,
rtexit; --rtshell-path is the PYTHONPATH that has rtshell and rtctree, with
an ORB) runs against ConsoleIn and ConsoleOut in each pair of languages
under test.

The naming service is started on --port with --naming, a command line in
which {port} and {dir} (a directory for its files) are replaced (default:
omniNames, on the PATH). The logs go to DIR/logs.
"""

import argparse
import os
import re
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
LANGS = ("cxx", "python", "ruby", "dotnet")


# --- What the consumer RTC (B) prints -----------------------------------

def simpleio_ok(out):
    # "Received: 12" (C++, Python), "Received: 12 (TimeStamp: ...)" (Ruby,
    # .NET)
    return len(re.findall(r"^Received:\s+\d+", out, re.M)) >= 5


def seqio_ok(out):
    return (
        # OpenRTM-aist-Python's SeqIn
        (out.count("Sequence Data") >= 3 and re.search(r"^\s+9\s+\d+\[", out, re.M))
        # OpenRTM-aist's (C++)
        or (out.count("Sequence type") >= 3 and re.search(r"^\s*9: .*\d+\[", out, re.M))
        # Ruby and .NET: "LongSeq    [1, 2, ...]" (and every other port)
        or all(len(re.findall(r"^%s\s+\[-?\d" % p, out, re.M)) >= 3
               for p in ("OctetSeq", "ShortSeq", "LongSeq", "FloatSeq", "DoubleSeq"))
        and all(len(re.findall(r"^%s\s+-?\d" % p, out, re.M)) >= 3
                for p in ("Octet", "Short", "Long", "Float", "Double"))
    )


SERVICE_INPUT = [
    "set_value 1.5",
    "set_value 2.5",
    "get_value",
    "get_value_history",
    "echo hello",
    "get_echo_history",
    "get_value",
]


def service_ok(out):
    # The consumers print a prompt ("> ") before what a command prints.
    return all(
        re.search(p, out, re.M)
        for p in (
            r"Set remote value:\s+1\.5",
            r"Current remote value:\s+2\.5",
            # get_value_history: "0: 1.5" (C++, Python) or "1.5" (Ruby, .NET)
            r"0 ?:\s+1\.5\s+1 ?:\s+2\.5|^(> )?1\.5\n2\.5$",
            # get_echo_history
            r"0 ?:\s+hello|^(> )?hello$",
        )
    )


# --- The RTCs of each language --------------------------------------------

# Each RTC of an example: {language: (program, instance name)}. The program
# is the C++ executable, the Python or Ruby script (relative to the
# directory of the example) or the .NET project.
RTCS = {
    "ConsoleIn": dict(cxx=("ConsoleInComp", "ConsoleIn0"),
                      python=("SimpleIO/ConsoleIn.py", "ConsoleIn0"),
                      ruby=("ConsoleIn.rb", "ConsoleIn0"),
                      dotnet=("ConsoleIn", "ConsoleIn0")),
    "ConsoleOut": dict(cxx=("ConsoleOutComp", "ConsoleOut0"),
                       python=("SimpleIO/ConsoleOut.py", "ConsoleOut0"),
                       ruby=("ConsoleOut.rb", "ConsoleOut0"),
                       dotnet=("ConsoleOut", "ConsoleOut0")),
    "SeqOut": dict(cxx=("SeqOutComp", "SeqOut0"),
                   python=("SeqIO/SeqOut.py", "SequenceOutComponent0"),
                   ruby=("SeqOut.rb", "SeqOut0"),
                   dotnet=("SeqOut", "SeqOut0")),
    "SeqIn": dict(cxx=("SeqInComp", "SeqIn0"),
                  python=("SeqIO/SeqIn.py", "SequenceInComponent0"),
                  ruby=("SeqIn.rb", "SeqIn0"),
                  dotnet=("SeqIn", "SeqIn0")),
    "MyServiceProvider": dict(cxx=("MyServiceProviderComp", "MyServiceProvider0"),
                              python=("SimpleService/MyServiceProvider.py", "MyServiceProvider0"),
                              ruby=("SimpleService/MyServiceProvider.rb", "MyServiceProvider0"),
                              dotnet=("SimpleService/MyServiceProvider", "MyServiceProvider0")),
    "MyServiceConsumer": dict(cxx=("MyServiceConsumerComp", "MyServiceConsumer0"),
                              python=("SimpleService/MyServiceConsumer.py", "MyServiceConsumer0"),
                              ruby=("SimpleService/MyServiceConsumer.rb", "MyServiceConsumer0"),
                              dotnet=("SimpleService/MyServiceConsumer", "MyServiceConsumer0")),
}

# The name (type.instance) of the MyService interface of the service port
# "MyService": OpenRTM-aist-Python's example names it differently from the
# others, so a consumer is mapped to a provider in another naming.
MYSERVICE_IFACE = {"python": "MyService.myservice0"}
MYSERVICE_IFACE_DEFAULT = "SimpleService::MyService.myservice"

SCENARIOS = {
    "simpleio": dict(a="ConsoleIn", b="ConsoleOut", pairs=["out:in"],
                     a_input="".join("%d\n" % i for i in range(1, 100001)),
                     check=simpleio_ok, secs=15),
    "seqio": dict(a="SeqOut", b="SeqIn", pairs=[], check=seqio_ok, secs=15),
    "simpleservice": dict(
        a="MyServiceProvider", b="MyServiceConsumer", pairs=[], port="MyService",
        b_input=SERVICE_INPUT, check=service_ok, secs=25,
        # The C++ provider's set_value and echo take 10 s each, as long as
        # the default call timeout of OpenRTM-aist (10 s).
        secs_cxx_a=50,
        conf="corba.args: -ORBclientCallTimeOutPeriod 30000\n",
    ),
}


class Failed(Exception):
    pass


class Runner(object):
    def __init__(self, args):
        self.args = args
        self.out = os.path.abspath(args.out)
        self.logs = os.path.join(self.out, "logs")
        os.makedirs(self.logs, exist_ok=True)
        self.nameserver = "localhost:%d" % args.port
        self.available = [lang for lang in LANGS if self.dir_of(lang)]
        self.under_test = [lang for lang in args.langs.split(",") if lang in self.available]
        conf = "corba.nameservers: %s\nnaming.formats: %%n.rtc\n" % self.nameserver
        conf += "manager.shutdown_on_nortcs: YES\n"
        if args.log_level:
            conf += "logger.enable: YES\nlogger.file_name: STDOUT\n"
            conf += "logger.log_level: %s\n" % args.log_level
        else:
            conf += "logger.enable: NO\n"
        self.base_conf = conf

    def dir_of(self, lang):
        a = self.args
        return {"cxx": a.cxx_examples, "python": a.python_openrtm and a.python_path,
                "ruby": a.ruby, "dotnet": a.dotnet}[lang]

    def conf(self, name, extra=""):
        path = os.path.join(self.out, name + ".conf")
        with open(path, "w") as f:
            f.write(self.base_conf + extra)
        return path

    def python_env(self, path):
        env = dict(os.environ, PYTHONUNBUFFERED="1")
        env["PYTHONPATH"] = path
        return env

    def start(self, lang, rtc, conf, log, stdin):
        """Starts the RTC rtc (a key of RTCS) in lang."""
        prog = RTCS[rtc][lang][0]
        a = self.args
        env = dict(os.environ)
        if lang == "cxx":
            argv, cwd = [os.path.join(os.path.abspath(a.cxx_examples), prog)], self.out
            if os.environ.get("OPENRTM_DIR"):
                lib = os.path.join(os.environ["OPENRTM_DIR"], "lib")
                env["LD_LIBRARY_PATH"] = lib + (os.pathsep + env["LD_LIBRARY_PATH"]
                                                if env.get("LD_LIBRARY_PATH") else "")
        elif lang == "python":
            path = os.path.join(os.path.abspath(a.python_openrtm), "OpenRTM_aist", "examples", prog)
            argv, cwd = [a.python, os.path.basename(path)], os.path.dirname(path)
            env = self.python_env(a.python_path)
        elif lang == "ruby":
            ruby = os.path.abspath(a.ruby)
            path = os.path.join(ruby, "examples", prog)
            argv = ["ruby", "-r" + os.path.join(HERE, "sync_stdout.rb"), os.path.basename(path)]
            cwd = os.path.dirname(path)
            lib = os.path.join(ruby, "lib")
            env["RUBYLIB"] = lib + (os.pathsep + env["RUBYLIB"] if env.get("RUBYLIB") else "")
        else:
            name = os.path.basename(prog)
            dll = os.path.join(os.path.abspath(a.dotnet), "examples", prog, "bin", "Release",
                               "net8.0", name + ".dll")
            argv, cwd = ["dotnet", dll], self.out
        return subprocess.Popen(argv + ["-f", conf], cwd=cwd, env=env, stdin=stdin,
                                stdout=log, stderr=subprocess.STDOUT, start_new_session=True)

    @staticmethod
    def stop(procs):
        for p in procs:
            try:
                os.killpg(p.pid, signal.SIGTERM)
            except OSError:
                pass
        for p in procs:
            try:
                p.wait(10)
            except subprocess.TimeoutExpired:
                os.killpg(p.pid, signal.SIGKILL)
                p.wait()

    # --- scenarios ----------------------------------------------------

    def pairs(self):
        return [(a, b) for a in self.available for b in self.available
                if (a in self.under_test or b in self.under_test)
                and (not self.args.pair or "%s:%s" % (a, b) in self.args.pair)]

    def mapping(self, sc, lang_a, lang_b, name_a, name_b):
        """The property that maps B's consumer interface to A's provider
        interface, when they are named differently."""
        if "port" not in sc:
            return []
        ia = MYSERVICE_IFACE.get(lang_a, MYSERVICE_IFACE_DEFAULT)
        ib = MYSERVICE_IFACE.get(lang_b, MYSERVICE_IFACE_DEFAULT)
        if ia == ib:
            return []
        port = sc["port"]
        return ["%s.port.%s.required.%s=%s.port.%s.provided.%s"
                % (name_b, port, ib, name_a, port, ia)]

    def scenario(self, name, lang_a, lang_b):
        sc = SCENARIOS[name]
        tag = "%s-%s-%s" % (name, lang_a, lang_b)
        name_a, name_b = RTCS[sc["a"]][lang_a][1], RTCS[sc["b"]][lang_b][1]
        conf = self.conf(name, sc.get("conf", ""))
        a_log = open(os.path.join(self.logs, tag + "-a.log"), "w")
        b_log_path = os.path.join(self.logs, tag + "-b.log")
        b_log = open(b_log_path, "w")
        procs = []
        b = b_in = None
        ok = False
        try:
            a_in = subprocess.DEVNULL
            if "a_input" in sc:
                path = os.path.join(self.out, name + "-a.in")
                with open(path, "w") as f:
                    f.write(sc["a_input"])
                a_in = open(path)
            procs.append(self.start(lang_a, sc["a"], conf, a_log, a_in))
            b_in = subprocess.PIPE if "b_input" in sc else subprocess.DEVNULL
            b = self.start(lang_b, sc["b"], conf, b_log, b_in)
            procs.append(b)
            conn = subprocess.run(
                [self.args.python, os.path.join(HERE, "connect.py"), self.nameserver,
                 name_a + ".rtc", name_b + ".rtc"]
                + sc["pairs"] + self.mapping(sc, lang_a, lang_b, name_a, name_b),
                env=self.python_env(self.args.python_path),
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                timeout=60, universal_newlines=True,
            )
            with open(os.path.join(self.logs, tag + "-connect.log"), "w") as f:
                f.write(conn.stdout)
            if conn.returncode != 0:
                raise Failed("connect failed (logs/%s-connect.log)" % tag)
            for line in sc.get("b_input", []):
                time.sleep(0.5)
                b.stdin.write((line + "\n").encode())
                b.stdin.flush()
            # Until B has printed what it should, at most secs seconds.
            deadline = time.time() + (sc.get("secs_cxx_a", sc["secs"]) if lang_a == "cxx"
                                      else sc["secs"])
            while True:
                b_log.flush()
                with open(b_log_path, errors="replace") as f:
                    ok = sc["check"](f.read())
                if ok or time.time() > deadline:
                    break
                time.sleep(0.5)
        finally:
            # End of input first: a consumer waits for a command in
            # on_execute, and its component cannot stop before that returns.
            if b_in == subprocess.PIPE and procs[-1:] == [b]:
                b.stdin.close()
            self.stop(procs)
            a_log.close()
            b_log.close()
        if not ok:
            raise Failed("unexpected output of %s (logs/%s-b.log)" % (name_b, tag))

    # --- rtshell --------------------------------------------------------

    def rt(self, log, cmd, *args, **kw):
        """Runs an rtshell command; returns its output."""
        code = ("import sys; from rtshell import %s as m; "
                "sys.argv = [%r] + sys.argv[1:]; sys.exit(m.main())" % (cmd, cmd))
        p = subprocess.run([self.args.python, "-c", code] + list(args),
                           env=self.python_env(self.args.rtshell_path), stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, universal_newlines=True, timeout=60)
        log.write("$ %s %s\n%s[rc=%d]\n" % (cmd, " ".join(args), p.stdout, p.returncode))
        log.flush()
        if p.returncode != kw.get("rc", 0):
            raise Failed("%s %s: exit status %d" % (cmd, " ".join(args), p.returncode))
        return p.stdout

    def states(self, log):
        out = self.rt(log, "rtls", "-l", "/localhost")
        return {m.group(2): m.group(1)
                for m in re.finditer(r"^(\w+)\s+.*\s(\S+\.rtc)$", out, re.M)}

    def rtshell(self, lang_in, lang_out):
        """ConsoleIn in lang_in and ConsoleOut in lang_out, driven by rtshell."""
        tag = "rtshell-%s-%s" % (lang_in, lang_out)
        IN, OUT = "/localhost/ConsoleIn0.rtc", "/localhost/ConsoleOut0.rtc"
        conf = self.conf("rtshell")
        in_log = open(os.path.join(self.logs, tag + "-in.log"), "w")
        out_log_path = os.path.join(self.logs, tag + "-out.log")
        out_log = open(out_log_path, "w")
        log = open(os.path.join(self.logs, tag + ".log"), "w")
        numbers = os.path.join(self.out, "rtshell-numbers.in")
        with open(numbers, "w") as f:
            f.write("".join("%d\n" % i for i in range(1, 100001)))
        procs = []

        def expect(what, ok):
            if not ok:
                raise Failed(what)

        def output():
            out_log.flush()
            with open(out_log_path, errors="replace") as f:
                return f.read()

        try:
            with open(numbers) as stdin:
                procs.append(self.start(lang_in, "ConsoleIn", conf, in_log, stdin))
            procs.append(self.start(lang_out, "ConsoleOut", conf, out_log, subprocess.DEVNULL))
            for _ in range(100):
                listed = self.rt(log, "rtls", "/localhost").split()
                if {"ConsoleIn0.rtc", "ConsoleOut0.rtc"} <= set(listed):
                    break
                time.sleep(0.2)
            else:
                raise Failed("rtls does not list ConsoleIn0.rtc and ConsoleOut0.rtc")

            out = self.rt(log, "rtcat", OUT)
            expect("rtcat: profile",
                   re.search(r"^ConsoleOut0\.rtc\s+Inactive", out, re.M)
                   and re.search(r"^\s*Type name\s+ConsoleOut$", out, re.M)
                   and "DataInPort: in" in out)
            out = self.rt(log, "rtcat", IN)
            expect("rtcat: ConsoleIn's OutPort", "DataOutPort: out" in out)

            self.rt(log, "rtcon", IN + ":out", OUT + ":in")
            expect("rtcat -l: connection",
                   "Connected to  %s:in" % OUT in self.rt(log, "rtcat", "-l", IN + ":out"))

            # The configuration parameter "prefix" of the Ruby and .NET
            # ConsoleOut (the C++ and Python ones have none).
            prefix = lang_out in ("ruby", "dotnet")
            if prefix:
                expect("rtconf list: prefix",
                       re.search(r"prefix\s+Received: ",
                                 self.rt(log, "rtconf", "-l", OUT, "list")))
                self.rt(log, "rtconf", OUT, "set", "prefix", "Got: ")
                expect("rtconf list after set",
                       re.search(r"prefix\s+Got: ", self.rt(log, "rtconf", "-l", OUT, "list")))
            else:
                expect("rtconf: configuration sets", "default" in self.rt(log, "rtconf", OUT, "list"))

            self.rt(log, "rtact", IN, OUT)
            st = self.states(log)
            expect("rtls -l after rtact: %r" % st,
                   st.get("ConsoleIn0.rtc") == st.get("ConsoleOut0.rtc") == "Active")
            time.sleep(2)
            self.rt(log, "rtdeact", IN, OUT)
            st = self.states(log)
            # OpenRTM-aist's (C++) ConsoleIn goes to the error state when
            # deactivated.
            in_states = ("Inactive", "Error") if lang_in == "cxx" else ("Inactive",)
            expect("rtls -l after rtdeact: %r" % st,
                   st.get("ConsoleIn0.rtc") in in_states and st.get("ConsoleOut0.rtc") == "Inactive")
            text = output()
            n = len(re.findall(r"^%s\s*\d+" % ("Got:" if prefix else "Received:"), text, re.M))
            expect("ConsoleOut printed %d values%s" % (n, " with the new prefix" if prefix else ""),
                   n >= 5)

            self.rt(log, "rtdis", IN + ":out")
            expect("rtcat -l after rtdis: still connected",
                   "Connected to" not in self.rt(log, "rtcat", "-l", IN + ":out"))

            # rtexit: ConsoleOut exits (and unbinds its name).
            self.rt(log, "rtexit", OUT)
            try:
                procs[1].wait(20)
            except subprocess.TimeoutExpired:
                raise Failed("ConsoleOut did not exit after rtexit")
            expect("rtls after rtexit lists ConsoleOut0.rtc",
                   "ConsoleOut0.rtc" not in self.rt(log, "rtls", "/localhost").split())

            # A process killed without unbinding its name leaves a zombie.
            os.killpg(procs[0].pid, signal.SIGKILL)
            procs[0].wait()
            out = self.rt(log, "rtls", "/localhost")
            expect("rtls after the kill: %r" % out, "*ConsoleIn0.rtc" in out.split())
        finally:
            self.stop(procs)
            for f in (in_log, out_log, log):
                f.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--out", required=True)
    ap.add_argument("--langs", default="ruby,dotnet", help="the languages under test")
    ap.add_argument("--cxx-examples")
    ap.add_argument("--python-openrtm")
    ap.add_argument("--python-path", help="PYTHONPATH of the Python RTCs and connect.py")
    ap.add_argument("--ruby")
    ap.add_argument("--dotnet")
    ap.add_argument("--rtshell-path", help="PYTHONPATH of rtshell")
    ap.add_argument("--naming", default="omniNames -start {port} -logdir {dir}")
    ap.add_argument("--python", default=sys.executable)
    ap.add_argument("--port", type=int, default=2809)
    ap.add_argument("--only", action="append", choices=sorted(SCENARIOS) + ["rtshell"])
    ap.add_argument("--pair", action="append", metavar="A:B",
                    help="only the languages A (producer, provider) and B (consumer)")
    ap.add_argument("--no-rtshell", action="store_true")
    ap.add_argument("--log-level", help="OpenRTM-aist's log (DEBUG, TRACE...) into each RTC's output")
    args = ap.parse_args()
    if not args.python_path:
        ap.error("--python-path is needed (connect.py)")

    runner = Runner(args)
    print("RTCs in: %s; under test: %s" % (", ".join(runner.available),
                                             ", ".join(runner.under_test)))
    naming_dir = os.path.join(runner.out, "naming")
    os.makedirs(naming_dir, exist_ok=True)
    for f in os.listdir(naming_dir):
        os.remove(os.path.join(naming_dir, f))
    naming = subprocess.Popen(
        [a.format(port=args.port, dir=naming_dir) for a in args.naming.split()],
        stdout=open(os.path.join(runner.logs, "naming.log"), "w"), stderr=subprocess.STDOUT,
    )
    jobs = []
    for name in sorted(SCENARIOS):
        if not args.only or name in args.only:
            for a, b in runner.pairs():
                jobs.append(("%-14s A=%-7s B=%-7s" % (name, a, b), runner.scenario, (name, a, b)))
    if args.rtshell_path and not args.no_rtshell and (not args.only or "rtshell" in args.only):
        for a in runner.under_test:
            for b in runner.under_test:
                jobs.append(("%-14s In=%-6s Out=%-6s" % ("rtshell", a, b), runner.rtshell, (a, b)))
    failed = 0
    try:
        time.sleep(1)
        for what, fn, fargs in jobs:
            start = time.time()
            try:
                fn(*fargs)
                why = ""
            except (Failed, subprocess.TimeoutExpired) as e:
                why = str(e)
            print("%-4s %s %5.1fs %s" % ("FAIL" if why else "ok", what, time.time() - start, why))
            sys.stdout.flush()
            failed += bool(why)
    finally:
        naming.terminate()
        naming.wait()
    print("\n%d of %d failed" % (failed, len(jobs)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
