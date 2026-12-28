// Builds the fuzz targets with the sanitizers in the image of
// fuzz.Dockerfile, runs the tests in that build, then fuzzes each target in
// turn for its share of the hours. The corpus stays in a Docker volume from
// run to run; inputs that failed are archived.
// Crashes, leaks, undefined behavior and fuzzing that could not run fail
// the build, running out of memory or time makes it unstable.

// Shares of the time, in percent.
def TARGETS = [['eval', 32], ['api', 22], ['reader', 11], ['json', 11],
               ['hash', 10], ['lexer', 7], ['number', 7]]

pipeline {
  agent {
    dockerfile {
      dir 'ci'
      filename 'fuzz.Dockerfile'
      // LeakSanitizer needs ptrace; the limit keeps the host from running
      // out of memory, so workers times 1.5 GB must fit.
      args '-v scheme-fuzz-corpus:/corpus --cap-add SYS_PTRACE' +
           ' --memory 8g --memory-swap 8g'
    }
  }
  options {
    disableConcurrentBuilds()
    buildDiscarder(logRotator(numToKeepStr: '30'))
    timeout(time: 24, unit: 'HOURS')
  }
  parameters {
    string(name: 'HOURS', defaultValue: '4',
           description: 'Hours of fuzzing over all targets')
    string(name: 'WORKERS', defaultValue: '2',
           description: 'Processes per target, each taking up to 1.5 GB')
  }
  environment {
    CC = 'clang'
    UBSAN_OPTIONS = 'print_stacktrace=1'
  }
  stages {
    stage('Build') {
      steps {
        sh '''
          cmake -S . -B build-fuzz -DCMAKE_BUILD_TYPE=Debug \
            -DSCHEME_SANITIZE=ON -DSCHEME_FUZZ=ON
          cmake --build build-fuzz -j "$(nproc)"
        '''
      }
    }
    stage('Test') {
      steps {
        sh 'ctest --test-dir build-fuzz --output-on-failure -j 2'
      }
    }
    stage('Fuzz') {
      steps {
        script {
          def total = (params.HOURS as double) * 3600
          def crashed = []
          def stalled = []
          sh 'rm -rf fuzz-out'
          for (entry in TARGETS) {
            def target = entry[0]
            int seconds = Math.max(60, (int) (total * entry[1] / 100))
            int status = sh(returnStatus: true, script:
                "ci/fuzz.sh build-fuzz ${target} ${seconds}" +
                " /corpus/${target} fuzz-out ${params.WORKERS}")
            if (status == 1) {
              crashed << target
            } else if (status == 2) {
              stalled << target
            } else if (status != 0) {
              error("fuzz_${target} could not run (${status}), see fuzz-out")
            }
          }
          if (crashed) {
            error("Crashes or leaks in ${crashed.join(', ')}")
          } else if (stalled) {
            unstable("Out of memory or time in ${stalled.join(', ')}")
          }
        }
      }
    }
  }
  post {
    always {
      archiveArtifacts artifacts: 'fuzz-out/**', allowEmptyArchive: true
    }
  }
}
