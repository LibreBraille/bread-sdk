"""A single shared bounded process runner serves SDK and native save bridges."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'runtime/bread-app-runtime/source'


@unittest.skipUnless(os.name == 'posix' and shutil.which('g++'), 'requires Linux C++ compiler')
class CoordinatorProcess(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.directory = Path(cls.tmp.name)
        source = cls.directory / 'run.cpp'
        source.write_text('''#include "activation.h"
#include <cstdlib>
int main(int argc,char **argv){
 if(argc!=3)return 90;
 signal(SIGCHLD,SIG_IGN);
 setenv("LD_PRELOAD","/untrusted",1);
 char action[]="save", argument[]="with spaces";
 char *const arguments[]={argv[1],action,argument,nullptr};
 return bread_coordinator_run(argv[1],arguments,static_cast<unsigned>(atoi(argv[2])))?0:3;
}
''')
        cls.binary = cls.directory / 'run'
        subprocess.run(['g++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
                        '-I' + str(HEADER), str(source), '-o', str(cls.binary)], check=True)

    def coordinator(self, body):
        script = self.directory / 'coordinator'
        script.write_text('#!/bin/sh\n' + body + '\n')
        script.chmod(0o755)
        return script

    def test_arguments_and_clean_environment_survive_ignored_sigchld(self):
        script = self.coordinator('[ "$#" = 2 ] && [ "$1" = save ] && [ "$2" = "with spaces" ] '
                                  '&& [ -z "${LD_PRELOAD+x}" ] && [ "$LANG" = C ]')
        result = subprocess.run([str(self.binary), str(script), '2000'], capture_output=True, text=True, timeout=4)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_failure_and_deadline_are_reported_without_hanging(self):
        for body in ('exit 12', 'exec sleep 30'):
            with self.subTest(body=body):
                script = self.coordinator(body)
                start = time.monotonic()
                result = subprocess.run([str(self.binary), str(script), '200'], capture_output=True, text=True, timeout=3)
                self.assertEqual(result.returncode, 3, result.stderr)
                self.assertLess(time.monotonic() - start, 2)

    def test_frozen_runner_works_without_a_sibling_analysis_tree(self):
        with tempfile.TemporaryDirectory() as temporary:
            standalone = Path(temporary)
            tests = standalone / 'tests'
            tests.mkdir()
            header = standalone / 'runtime/bread-app-runtime/source'
            header.mkdir(parents=True)
            shutil.copyfile(HEADER / 'activation.h', header / 'activation.h')
            source = tests / Path(__file__).name
            shutil.copyfile(__file__, source)
            result = subprocess.run([sys.executable, str(source),
                'CoordinatorProcess.test_arguments_and_clean_environment_survive_ignored_sigchld', '-v'],
                capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_successful_decision_tolerates_a_slow_supervisor_exit(self):
        source = self.directory / 'slow-exit.c'
        source.write_text('''#define _GNU_SOURCE
#include <dlfcn.h>
#include <unistd.h>
static ssize_t (*real_write)(int,const void*,size_t);
__attribute__((constructor)) static void init(void){real_write=dlsym(RTLD_NEXT,"write");}
ssize_t write(int fd,const void *buffer,size_t size){
 ssize_t count=real_write(fd,buffer,size);
 if(fd==3 && size==1 && *(const char*)buffer=='A')usleep(250000);
 return count;
}
''')
        shim = self.directory / 'slow-exit.so'
        subprocess.run(['gcc', '-shared', '-fPIC', str(source), '-ldl', '-o', str(shim)], check=True)
        script = self.coordinator('exit 0')
        result = subprocess.run([str(self.binary), str(script), '2000'],
                                env=dict(os.environ, LD_PRELOAD=str(shim)),
                                capture_output=True, text=True, timeout=4)
        self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
