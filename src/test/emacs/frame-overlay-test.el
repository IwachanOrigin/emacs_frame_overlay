;;; frame-overlay-test.el --- Tests for frame-overlay -*- lexical-binding: t; -*-

(require 'ert)
(require 'cl-lib)
(require 'frame-overlay)

;;; Position

(ert-deftest frame-overlay-test-position-code-top-left ()
  (let ((frame-overlay-position 'top-left))
    (should (= (frame-overlay--position-code) 0))))

(ert-deftest frame-overlay-test-position-code-top-right ()
  (let ((frame-overlay-position 'top-right))
    (should (= (frame-overlay--position-code) 1))))

(ert-deftest frame-overlay-test-position-code-bottom-left ()
  (let ((frame-overlay-position 'bottom-left))
    (should (= (frame-overlay--position-code) 2))))

(ert-deftest frame-overlay-test-position-code-bottom-right ()
  (let ((frame-overlay-position 'bottom-right))
    (should (= (frame-overlay--position-code) 3))))

(ert-deftest frame-overlay-test-position-code-center ()
  (let ((frame-overlay-position 'center))
    (should (= (frame-overlay--position-code) 4))))

(ert-deftest frame-overlay-test-position-code-invalid ()
  (let ((frame-overlay-position 'invalid-position))
    (should-error
     (frame-overlay--position-code))))


;;; Size mode

(ert-deftest frame-overlay-test-size-mode-code-fixed ()
  (let ((frame-overlay-size-mode 'fixed))
    (should (= (frame-overlay--size-mode-code) 0))))

(ert-deftest frame-overlay-test-size-mode-code-fit ()
  (let ((frame-overlay-size-mode 'fit))
    (should (= (frame-overlay--size-mode-code) 1))))

(ert-deftest frame-overlay-test-size-mode-code-invalid ()
  (let ((frame-overlay-size-mode 'invalid-size-mode))
    (should-error
     (frame-overlay--size-mode-code))))

;;; Image option validation

(ert-deftest frame-overlay-test-image-options-valid ()
  (let ((frame-overlay-scale 1.0)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (frame-overlay--validate-image-options)))

(ert-deftest frame-overlay-test-image-options-invalid-scale-zero ()
  (let ((frame-overlay-scale 0)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (should-error
     (frame-overlay--validate-image-options)
     :type 'user-error)))

(ert-deftest frame-overlay-test-image-options-invalid-scale-minus ()
  (let ((frame-overlay-scale -1.0)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (should-error
     (frame-overlay--validate-image-options)
     :type 'user-error)))

(ert-deftest frame-overlay-test-image-options-invalid-alpha-high ()
  (let ((frame-overlay-scale 1.0)
        (frame-overlay-image-alpha 256)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (should-error
     (frame-overlay--validate-image-options)
     :type 'user-error)))

(ert-deftest frame-overlay-test-image-options-invalid-alpha-minus ()
  (let ((frame-overlay-scale 1.0)
        (frame-overlay-image-alpha -1)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (should-error
     (frame-overlay--validate-image-options)
     :type 'user-error)))

(ert-deftest frame-overlay-test-image-options-invalid-margin-x ()
  (let ((frame-overlay-scale 1.0)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24.1)
        (frame-overlay-margin-y 24))
    (should-error
     (frame-overlay--validate-image-options)
     :type 'user-error)))

(ert-deftest frame-overlay-test-image-options-invalid-margin-y ()
  (let ((frame-overlay-scale 1.0)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24.1))
    (should-error
     (frame-overlay--validate-image-options)
     :type 'user-error)))


(ert-deftest frame-overlay-test-image-options-invalid-size-mode ()
  (let ((frame-overlay-size-mode 'invalid-size-mode)
        (frame-overlay-scale 1.0)
        (frame-overlay-frame-ratio 0.35)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (should-error
     (frame-overlay--validate-image-options)
     :type 'user-error)))

(ert-deftest frame-overlay-test-image-options-fit-valid ()
  (let ((frame-overlay-size-mode 'fit)
        (frame-overlay-scale 1.0)
        (frame-overlay-frame-ratio 0.35)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (frame-overlay--validate-image-options)))

(ert-deftest frame-overlay-test-image-options-fit-invalid-ratio-zero ()
  (let ((frame-overlay-size-mode 'fit)
        (frame-overlay-scale 1.0)
        (frame-overlay-frame-ratio 0)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (should-error
     (frame-overlay--validate-image-options)
     :type 'user-error)))

(ert-deftest frame-overlay-test-image-options-fit-invalid-ratio-minus ()
  (let ((frame-overlay-size-mode 'fit)
        (frame-overlay-scale 1.0)
        (frame-overlay-frame-ratio -0.1)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (should-error
     (frame-overlay--validate-image-options)
     :type 'user-error)))

(ert-deftest frame-overlay-test-image-options-fit-invalid-ratio-high ()
  (let ((frame-overlay-size-mode 'fit)
        (frame-overlay-scale 1.0)
        (frame-overlay-frame-ratio 1.1)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (should-error
     (frame-overlay--validate-image-options)
     :type 'user-error)))

(ert-deftest frame-overlay-test-image-options-fit-invalid-ratio-not-number ()
  (let ((frame-overlay-size-mode 'fit)
        (frame-overlay-scale 1.0)
        (frame-overlay-frame-ratio 'invalid)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (should-error
     (frame-overlay--validate-image-options)
     :type 'user-error)))

(ert-deftest frame-overlay-test-image-options-fit-does-not-require-positive-scale ()
  (let ((frame-overlay-size-mode 'fit)
        (frame-overlay-scale 0)
        (frame-overlay-frame-ratio 0.35)
        (frame-overlay-image-alpha 255)
        (frame-overlay-margin-x 24)
        (frame-overlay-margin-y 24))
    (frame-overlay--validate-image-options)))

;;; Native image argument forwarding

(ert-deftest frame-overlay-test-show-file-fixed-native-arguments ()
  (let ((file (make-temp-file "frame-overlay-test-" nil ".png"))
        (frame-overlay-size-mode 'fixed)
        (frame-overlay-scale 0.5)
        (frame-overlay-frame-ratio 0.35)
        (frame-overlay-position 'bottom-right)
        (frame-overlay-margin-x 12)
        (frame-overlay-margin-y 34)
        (frame-overlay-image-alpha 200)
        (captured-args nil))
    (unwind-protect
        (cl-letf (((symbol-function 'window-system)
                   (lambda (&optional _frame) 'w32))
                  ((symbol-function 'frame-overlay--native-id)
                   (lambda (_frame _parameter) 1234))
                  ((symbol-function 'frame-overlay-module-show-file)
                   (lambda (&rest args)
                     (setq captured-args args)
                     t))
                  ((symbol-function 'frame-overlay--start-tracking)
                   (lambda () nil)))
          (should (frame-overlay--show-file file))
          (should
           (equal captured-args
                  (list 1234
                        (expand-file-name file)
                        0.5
                        3
                        12
                        34
                        200
                        0
                        0.35))))
      (delete-file file))))

(ert-deftest frame-overlay-test-show-file-fit-native-arguments ()
  (let ((file (make-temp-file "frame-overlay-test-" nil ".png"))
        (frame-overlay-size-mode 'fit)
        (frame-overlay-scale 1.0)
        (frame-overlay-frame-ratio 0.4)
        (frame-overlay-position 'center)
        (frame-overlay-margin-x 20)
        (frame-overlay-margin-y 30)
        (frame-overlay-image-alpha 180)
        (captured-args nil))
    (unwind-protect
        (cl-letf (((symbol-function 'window-system)
                   (lambda (&optional _frame) 'w32))
                  ((symbol-function 'frame-overlay--native-id)
                   (lambda (_frame _parameter) 5678))
                  ((symbol-function 'frame-overlay-module-show-file)
                   (lambda (&rest args)
                     (setq captured-args args)
                     t))
                  ((symbol-function 'frame-overlay--start-tracking)
                   (lambda () nil)))
          (should (frame-overlay--show-file file))
          (should
           (equal captured-args
                  (list 5678
                        (expand-file-name file)
                        1.0
                        4
                        20
                        30
                        180
                        1
                        0.4))))
      (delete-file file))))

;;; Playlist validation

(ert-deftest frame-overlay-test-playlist-empty ()
  (let ((frame-overlay-playlist nil)
        (frame-overlay-playlist-interval 5.0))
    (should-error
     (frame-overlay--validate-playlist)
     :type 'user-error)))

(ert-deftest frame-overlay-test-playlist-not-list ()
  (let ((frame-overlay-playlist "a.png")
        (frame-overlay-playlist-interval 5.0))
    (should-error
     (frame-overlay--validate-playlist)
     :type 'user-error)))

(ert-deftest frame-overlay-test-playlist-interval-zero ()
  (let ((frame-overlay-playlist '("a.png"))
        (frame-overlay-playlist-interval 0))
    (should-error
     (frame-overlay--validate-playlist)
     :type 'user-error)))

(ert-deftest frame-overlay-test-playlist-interval-minus ()
  (let ((frame-overlay-playlist '("a.png"))
        (frame-overlay-playlist-interval -1))
    (should-error
     (frame-overlay--validate-playlist)
     :type 'user-error)))

(ert-deftest frame-overlay-test-playlist-valid ()
  (let ((frame-overlay-playlist '("a.png"))
        (frame-overlay-playlist-interval 5.0))
    (frame-overlay--validate-playlist)))

;;; Directory PNG scan

(ert-deftest frame-overlay-test-directory-png-files ()
  (let ((directory (make-temp-file "frame-overlay-test-" t)))
    (unwind-protect
        (progn
          (with-temp-file (expand-file-name "a.png" directory))
          (with-temp-file (expand-file-name "b.PNG" directory))
          (with-temp-file (expand-file-name "c.txt" directory))

          (let ((files
                 (frame-overlay--directory-png-files directory nil)))
            (should (= (length files) 2))
            (should
             (equal
              (mapcar #'file-name-nondirectory files)
              '("a.png" "b.PNG")))))
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-directory-png-files-empty ()
  (let ((directory (make-temp-file "frame-overlay-test-" t)))
    (unwind-protect
        (should-not
         (frame-overlay--directory-png-files directory nil))
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-directory-png-files-nonexistent ()
  (let ((directory
         (expand-file-name
          "frame-overlay-directory-that-does-not-exist"
          temporary-file-directory)))
    (when (file-exists-p directory)
      (delete-directory directory t))
    (should-error
     (frame-overlay--directory-png-files directory nil)
     :type 'user-error)))

(ert-deftest frame-overlay-test-directory-png-files-nonrecursive ()
  (let ((directory (make-temp-file "frame-overlay-test-" t)))
    (unwind-protect
        (let ((subdirectory (expand-file-name "sub" directory)))
          (make-directory subdirectory)
          (with-temp-file (expand-file-name "root.png" directory))
          (with-temp-file (expand-file-name "child.png" subdirectory))

          (let ((files
                 (frame-overlay--directory-png-files directory nil)))
            (should
             (equal
              (mapcar #'file-name-nondirectory files)
              '("root.png")))))
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-directory-png-files-recursive ()
  (let ((directory (make-temp-file "frame-overlay-test-" t)))
    (unwind-protect
        (let ((subdirectory (expand-file-name "sub" directory)))
          (make-directory subdirectory)
          (with-temp-file (expand-file-name "root.png" directory))
          (with-temp-file (expand-file-name "child.png" subdirectory))

          (let ((files
                 (frame-overlay--directory-png-files directory t)))
            (should (= (length files) 2))
            (should
             (equal
              (sort
               (mapcar #'file-name-nondirectory files)
               #'string-lessp)
              '("child.png" "root.png")))))
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-directory-png-files-sorted ()
  (let ((directory (make-temp-file "frame-overlay-test-" t)))
    (unwind-protect
        (progn
          (with-temp-file (expand-file-name "z.png" directory))
          (with-temp-file (expand-file-name "a.png" directory))
          (with-temp-file (expand-file-name "m.png" directory))

          (let ((files
                 (frame-overlay--directory-png-files directory nil)))
            (should
             (equal
              (mapcar #'file-name-nondirectory files)
              '("a.png" "m.png" "z.png")))))
      (delete-directory directory t))))

;;; Playlist movement

(ert-deftest frame-overlay-test-playlist-next ()
  (let ((frame-overlay-playlist '("a.png" "b.png" "c.png"))
        (frame-overlay-playlist-interval 5.0)
        (frame-overlay-playlist--index 0)
        (frame-overlay-playlist-loop t))
    (cl-letf (((symbol-function 'frame-overlay--show-file)
               (lambda (&rest _args) t)))
      (frame-overlay-playlist-next)
      (should (= frame-overlay-playlist--index 1)))))

(ert-deftest frame-overlay-test-playlist-next-loop ()
  (let ((frame-overlay-playlist '("a.png" "b.png" "c.png"))
        (frame-overlay-playlist-interval 5.0)
        (frame-overlay-playlist--index 2)
        (frame-overlay-playlist-loop t))
    (cl-letf (((symbol-function 'frame-overlay--show-file)
               (lambda (&rest _args) t)))
      (frame-overlay-playlist-next)
      (should (= frame-overlay-playlist--index 0)))))

(ert-deftest frame-overlay-test-playlist-next-no-loop ()
  (let ((frame-overlay-playlist '("a.png" "b.png" "c.png"))
        (frame-overlay-playlist-interval 5.0)
        (frame-overlay-playlist--index 2)
        (frame-overlay-playlist-loop nil)
        (timer-stopped nil))
    (cl-letf (((symbol-function 'frame-overlay-playlist--stop-timer)
               (lambda ()
                 (setq timer-stopped t))))
      (frame-overlay-playlist-next)
      (should (= frame-overlay-playlist--index 2))
      (should timer-stopped))))

(ert-deftest frame-overlay-test-playlist-previous ()
  (let ((frame-overlay-playlist '("a.png" "b.png" "c.png"))
        (frame-overlay-playlist-interval 5.0)
        (frame-overlay-playlist--index 2)
        (frame-overlay-playlist-loop t))
    (cl-letf (((symbol-function 'frame-overlay--show-file)
               (lambda (&rest _args) t)))
      (frame-overlay-playlist-previous)
      (should (= frame-overlay-playlist--index 1)))))

(ert-deftest frame-overlay-test-playlist-previous-loop ()
  (let ((frame-overlay-playlist '("a.png" "b.png" "c.png"))
        (frame-overlay-playlist-interval 5.0)
        (frame-overlay-playlist--index 0)
        (frame-overlay-playlist-loop t))
    (cl-letf (((symbol-function 'frame-overlay--show-file)
               (lambda (&rest _args) t)))
      (frame-overlay-playlist-previous)
      (should (= frame-overlay-playlist--index 2)))))

(ert-deftest frame-overlay-test-playlist-previous-no-loop ()
  (let ((frame-overlay-playlist '("a.png" "b.png" "c.png"))
        (frame-overlay-playlist-interval 5.0)
        (frame-overlay-playlist--index 0)
        (frame-overlay-playlist-loop nil))
    (cl-letf (((symbol-function 'frame-overlay--show-file)
               (lambda (&rest _args) t)))
      (frame-overlay-playlist-previous)
      (should (= frame-overlay-playlist--index 0)))))

(ert-deftest frame-overlay-test-playlist-show-index-out-of-range ()
  (let ((frame-overlay-playlist '("a.png" "b.png"))
        (frame-overlay-playlist-interval 5.0)
        (frame-overlay-playlist--index 0))
    (should-error
     (frame-overlay-playlist-show-index 2)
     :type 'user-error)))

;;; Directory playlist

(ert-deftest frame-overlay-test-playlist-load-directory ()
  (let ((directory (make-temp-file "frame-overlay-test-" t))
        (frame-overlay-playlist nil)
        (frame-overlay-playlist--index 99)
        (frame-overlay-playlist-recursive nil))
    (unwind-protect
        (progn
          (with-temp-file (expand-file-name "b.png" directory))
          (with-temp-file (expand-file-name "a.png" directory))
          (with-temp-file (expand-file-name "ignore.txt" directory))

          (should
           (frame-overlay-playlist-load-directory directory))

          (should (= frame-overlay-playlist--index 0))
          (should
           (equal
            (mapcar #'file-name-nondirectory frame-overlay-playlist)
            '("a.png" "b.png"))))
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-playlist-load-directory-empty ()
  (let ((directory (make-temp-file "frame-overlay-test-" t))
        (frame-overlay-playlist nil)
        (frame-overlay-playlist--index 0)
        (frame-overlay-playlist-recursive nil))
    (unwind-protect
        (should-error
         (frame-overlay-playlist-load-directory directory)
         :type 'user-error)
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-playlist-load-directory-resets-index ()
  (let ((directory (make-temp-file "frame-overlay-test-" t))
        (frame-overlay-playlist '("old.png"))
        (frame-overlay-playlist--index 5)
        (frame-overlay-playlist-recursive nil))
    (unwind-protect
        (progn
          (with-temp-file (expand-file-name "new.png" directory))
          (frame-overlay-playlist-load-directory directory)
          (should (= frame-overlay-playlist--index 0)))
      (delete-directory directory t))))

;;; Native module build decision

(ert-deftest frame-overlay-test-module-needs-build-missing-module ()
  (let ((directory (make-temp-file "frame-overlay-test-" t)))
    (unwind-protect
        (let ((module-file (expand-file-name "frame-overlay-module.dll"
                                            directory)))
          (cl-letf (((symbol-function 'frame-overlay--module-file)
                     (lambda () module-file))
                    ((symbol-function 'frame-overlay--native-source-files)
                     (lambda () nil)))
            (should
             (frame-overlay--module-needs-build-p))))
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-module-needs-build-source-newer ()
  (let ((directory (make-temp-file "frame-overlay-test-" t)))
    (unwind-protect
        (let ((module-file (expand-file-name "frame-overlay-module.dll"
                                            directory))
              (source-file (expand-file-name "source.cpp"
                                            directory)))
          (with-temp-file module-file)
          (with-temp-file source-file)

          (let ((now (current-time)))
            (set-file-times module-file
                            (time-subtract now (seconds-to-time 60)))
            (set-file-times source-file now))

          (cl-letf (((symbol-function 'frame-overlay--module-file)
                     (lambda () module-file))
                    ((symbol-function 'frame-overlay--native-source-files)
                     (lambda () (list source-file))))
            (should
             (frame-overlay--module-needs-build-p))))
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-module-needs-build-module-newer ()
  (let ((directory (make-temp-file "frame-overlay-test-" t)))
    (unwind-protect
        (let ((module-file (expand-file-name "frame-overlay-module.dll"
                                            directory))
              (source-file (expand-file-name "source.cpp"
                                            directory)))
          (with-temp-file module-file)
          (with-temp-file source-file)

          (let ((now (current-time)))
            (set-file-times source-file
                            (time-subtract now (seconds-to-time 60)))
            (set-file-times module-file now))

          (cl-letf (((symbol-function 'frame-overlay--module-file)
                     (lambda () module-file))
                    ((symbol-function 'frame-overlay--native-source-files)
                     (lambda () (list source-file))))
            (should-not
             (frame-overlay--module-needs-build-p))))
      (delete-directory directory t))))


(ert-deftest frame-overlay-test-video-first-frame-fit-options ()
  (let ((file (make-temp-file "frame-overlay-video-test-" nil ".mp4"))
        (frame-overlay-size-mode 'fit)
        (frame-overlay-frame-ratio 0.75)
        (frame-overlay--file nil)
        (frame-overlay--frame nil)
        captured)
    (unwind-protect
        (cl-letf (((symbol-function 'window-system)
                   (lambda (&optional _frame) 'w32))
                  ((symbol-function 'frame-overlay--native-id)
                   (lambda (&rest _args) 1234))
                  ((symbol-function 'frame-overlay-module-video-first-frame)
                   (lambda (&rest args) (setq captured args) t))
                  ((symbol-function 'frame-overlay--start-tracking)
                   (lambda () nil))
                  ((symbol-function 'frame-overlay-playlist--stop-timer)
                   (lambda () nil)))
          (should (frame-overlay-video-show-first-frame file))
          (should (equal (nth 0 captured) 1234))
          (should (equal (nth 1 captured) file))
          (should (equal (nth 7 captured) 1))
          (should (equal (nth 8 captured) 0.75))
          (should-not frame-overlay--file))
      (delete-file file))))

;; Video playback controller tests (no DLL or Windows video needed).
(ert-deftest frame-overlay-test-video-play-passes-options ()
  (let ((file (make-temp-file "frame-overlay-video-" nil ".mp4"))
        (frame-overlay-size-mode 'fit)
        (frame-overlay-frame-ratio 0.7)
        (frame-overlay-video-backend 'cpu)
        (frame-overlay-gpu-adapter 0)
        (frame-overlay-video-loop t)
        (frame-overlay--video-timer nil)
        captured)
    (unwind-protect
        (cl-letf (((symbol-function 'window-system)
                   (lambda (&optional _frame) 'w32))
                  ((symbol-function 'frame-overlay--native-id)
                   (lambda (&rest _args) 123))
                  ((symbol-function 'frame-overlay-module-video-play)
                   (lambda (&rest args) (setq captured args) t))
                  ((symbol-function 'frame-overlay-module-video-stop)
                   (lambda () t))
                  ((symbol-function 'frame-overlay-playlist--stop-timer)
                   (lambda () nil))
                  ((symbol-function 'frame-overlay--start-tracking)
                   (lambda () nil))
                  ((symbol-function 'run-with-timer)
                   (lambda (&rest _args) 'mock-timer)))
          (should (frame-overlay-video-play file))
          (should (= (nth 0 captured) 123))
          (should (equal (nth 1 captured) file))
          (should (= (nth 7 captured) 1))
          (should (= (nth 8 captured) 0.7))
          (should (= (nth 9 captured) 1))
          ;; Preserve CPU mode and the optional module arguments.
          (should (= (nth 10 captured) 0))
          (should (= (nth 11 captured) 0)))
      (delete-file file))))


(ert-deftest frame-overlay-test-gpu-video-does-not-create-lisp-timer ()
  (let ((file (make-temp-file "frame-overlay-gpu-" nil ".mp4"))
        (frame-overlay-video-backend 'gpu)
        (frame-overlay-gpu-adapter 1)
        (frame-overlay--video-timer nil)
        (frame-overlay--frame nil)
        (timer-called nil)
        captured)
    (unwind-protect
        (cl-letf (((symbol-function 'window-system)
                   (lambda (&optional _frame) 'w32))
                  ((symbol-function 'frame-overlay--native-id)
                   (lambda (&rest _args) 123))
                  ((symbol-function 'frame-overlay-module-video-play)
                   (lambda (&rest args) (setq captured args) t))
                  ((symbol-function 'frame-overlay-module-video-stop)
                   (lambda () t))
                  ((symbol-function 'frame-overlay-playlist--stop-timer)
                   (lambda () nil))
                  ((symbol-function 'frame-overlay--start-tracking)
                   (lambda () nil))
                  ((symbol-function 'run-with-timer)
                   (lambda (&rest _args) (setq timer-called t) nil)))
          (should (frame-overlay-video-play file))
          (should (= (nth 10 captured) 1))
          (should (= (nth 11 captured) 1))
          (should-not timer-called)
          (should-not frame-overlay--video-timer))
      (delete-file file))))

(ert-deftest frame-overlay-test-gpu-opacity-command ()
  (let ((frame-overlay-image-alpha 255)
        received)
    (cl-letf (((symbol-function 'frame-overlay-module-gpu-set-opacity)
               (lambda (alpha) (setq received alpha) t)))
      (should (frame-overlay-video-set-opacity 80))
      (should (= received 80))
      (should (= frame-overlay-image-alpha 80))
      (should-error (frame-overlay-video-set-opacity 256)
                    :type 'user-error))))

(ert-deftest frame-overlay-test-video-tick-stops-on-eof ()
  (let (stopped)
    (cl-letf (((symbol-function 'frame-overlay-module-video-pump)
               (lambda () t))
              ((symbol-function 'frame-overlay-module-video-status)
               (lambda () 'finished))
              ((symbol-function 'frame-overlay-video-stop)
               (lambda () (setq stopped t))))
      (frame-overlay--video-tick)
      (should stopped))))

(ert-deftest frame-overlay-test-video-tick-reports-decode-error ()
  (let (stopped reported)
    (cl-letf (((symbol-function 'frame-overlay-module-video-pump)
               (lambda () nil))
              ((symbol-function 'frame-overlay-module-video-status)
               (lambda () 'error))
              ((symbol-function 'frame-overlay-module-video-last-error)
               (lambda () "ReadSample (HRESULT 0xC00D36B4)"))
              ((symbol-function 'frame-overlay-video-stop)
               (lambda () (setq stopped t)))
              ((symbol-function 'message)
               (lambda (format-string &rest args)
                 (setq reported (apply #'format format-string args)))))
      (frame-overlay--video-tick)
      (should stopped)
      (should (string-match-p "ReadSample" reported)))))

(ert-deftest frame-overlay-test-video-directory-scan-sorted-recursive ()
  (let* ((directory (make-temp-file "frame-overlay-video-dir-" t))
         (subdirectory (expand-file-name "sub" directory)))
    (unwind-protect
        (progn
          (make-directory subdirectory)
          (dolist (name '("02.mp4" "01.MP4" "03.m4v" "04.MOV" "skip.png"))
            (with-temp-file (expand-file-name name directory)))
          (with-temp-file (expand-file-name "05.mp4" subdirectory))
          (should (equal (mapcar #'file-name-nondirectory
                                 (frame-overlay--directory-video-files directory))
                         '("01.MP4" "02.mp4" "03.m4v" "04.MOV")))
          (should (= (length (frame-overlay--directory-video-files directory t))
                     5)))
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-video-directory-no-files ()
  (let ((directory (make-temp-file "frame-overlay-video-dir-" t)))
    (unwind-protect
        (progn
          (should-error (frame-overlay-video-play-directory directory)
                        :type 'user-error)
          (should-not frame-overlay-video-directory--files))
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-video-directory-gpu-advances-and-wraps ()
  (let ((directory (make-temp-file "frame-overlay-video-dir-" t))
        (frame-overlay-video-backend 'gpu)
        (frame-overlay-video-loop t)
        (frame-overlay-video-directory-loop t)
        (frame-overlay-video-directory-check-interval 3600)
        (frame-overlay-video-directory--timer nil)
        (frame-overlay-video-directory--files nil)
        (frame-overlay-video-directory--index 0)
        (frame-overlay--video-timer nil)
        (native-status 'playing)
        calls)
    (unwind-protect
        (progn
          (with-temp-file (expand-file-name "b.mp4" directory))
          (with-temp-file (expand-file-name "a.mp4" directory))
          (cl-letf (((symbol-function 'window-system)
                     (lambda (&optional _frame) 'w32))
                    ((symbol-function 'frame-overlay--native-id)
                     (lambda (&rest _args) 100))
                    ((symbol-function 'frame-overlay-module-video-play)
                     (lambda (&rest args) (push args calls) t))
                    ((symbol-function 'frame-overlay-module-video-stop)
                     (lambda () t))
                    ((symbol-function 'frame-overlay-module-video-status)
                     (lambda () native-status))
                    ((symbol-function 'frame-overlay-playlist--stop-timer)
                     (lambda () nil))
                    ((symbol-function 'frame-overlay--start-tracking)
                     (lambda () nil)))
            (should (frame-overlay-video-play-directory directory))
            (should (timerp frame-overlay-video-directory--timer))
            (should-not (timerp frame-overlay--video-timer))
            (should (equal (file-name-nondirectory (nth 1 (car calls))) "a.mp4"))
            (should (= (nth 9 (car calls)) 0)) ; Suppress single-file looping.
            (setq native-status 'finished)
            (frame-overlay-video-directory--tick)
            (should (equal (file-name-nondirectory (nth 1 (car calls))) "b.mp4"))
            (should (= frame-overlay-video-directory--index 1))
            (frame-overlay-video-directory--tick)
            (should (equal (file-name-nondirectory (nth 1 (car calls))) "a.mp4"))
            (should (= frame-overlay-video-directory--index 0))
            (frame-overlay-video-directory-stop)
            (should-not (timerp frame-overlay-video-directory--timer))
            (should-not frame-overlay-video-directory--files)))
      (frame-overlay-video-directory--cancel)
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-video-directory-no-loop-stops-after-last ()
  (let ((directory (make-temp-file "frame-overlay-video-dir-" t))
        (frame-overlay-video-backend 'gpu)
        (frame-overlay-video-directory-loop nil)
        (frame-overlay-video-directory-check-interval 3600)
        (frame-overlay-video-directory--timer nil)
        (frame-overlay-video-directory--files nil)
        (native-status 'playing)
        calls)
    (unwind-protect
        (progn
          (with-temp-file (expand-file-name "only.mp4" directory))
          (cl-letf (((symbol-function 'window-system)
                     (lambda (&optional _frame) 'w32))
                    ((symbol-function 'frame-overlay--native-id)
                     (lambda (&rest _args) 100))
                    ((symbol-function 'frame-overlay-module-video-play)
                     (lambda (&rest args) (push args calls) t))
                    ((symbol-function 'frame-overlay-module-video-stop)
                     (lambda () t))
                    ((symbol-function 'frame-overlay-module-video-status)
                     (lambda () native-status))
                    ((symbol-function 'frame-overlay-playlist--stop-timer)
                     (lambda () nil))
                    ((symbol-function 'frame-overlay--start-tracking)
                     (lambda () nil)))
            (frame-overlay-video-play-directory directory)
            (setq native-status 'finished)
            (frame-overlay-video-directory--tick)
            (should (= (length calls) 1))
            (should-not frame-overlay-video-directory--files)
            (should-not (timerp frame-overlay-video-directory--timer))))
      (frame-overlay-video-directory--cancel)
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-video-directory-direct-play-cancels-list ()
  (let ((directory (make-temp-file "frame-overlay-video-dir-" t))
        (frame-overlay-video-backend 'gpu)
        (frame-overlay-video-directory-check-interval 3600)
        (frame-overlay-video-directory--timer nil)
        (frame-overlay-video-directory--files nil))
    (unwind-protect
        (progn
          (with-temp-file (expand-file-name "a.mp4" directory))
          (with-temp-file (expand-file-name "single.mp4" directory))
          (cl-letf (((symbol-function 'window-system)
                     (lambda (&optional _frame) 'w32))
                    ((symbol-function 'frame-overlay--native-id)
                     (lambda (&rest _args) 100))
                    ((symbol-function 'frame-overlay-module-video-play)
                     (lambda (&rest _args) t))
                    ((symbol-function 'frame-overlay-module-video-stop)
                     (lambda () t))
                    ((symbol-function 'frame-overlay-playlist--stop-timer)
                     (lambda () nil))
                    ((symbol-function 'frame-overlay--start-tracking)
                     (lambda () nil)))
            (frame-overlay-video-play-directory directory)
            (should (timerp frame-overlay-video-directory--timer))
            (frame-overlay-video-play (expand-file-name "single.mp4" directory))
            (should-not frame-overlay-video-directory--files)
            (should-not (timerp frame-overlay-video-directory--timer))))
      (frame-overlay-video-directory--cancel)
      (delete-directory directory t))))

(ert-deftest frame-overlay-test-video-tick-retains-directory-on-eof ()
  (let ((frame-overlay-video-directory--files '("a.mp4"))
        stopped)
    (cl-letf (((symbol-function 'frame-overlay-module-video-pump)
               (lambda () t))
              ((symbol-function 'frame-overlay-module-video-status)
               (lambda () 'finished))
              ((symbol-function 'frame-overlay-video-stop)
               (lambda () (setq stopped t))))
      (frame-overlay--video-tick)
      (should-not stopped))))

(ert-deftest frame-overlay-test-video-directory-stops-on-gpu-error ()
  (let ((frame-overlay-video-directory--files '("a.mp4"))
        stopped reported)
    (cl-letf (((symbol-function 'frame-overlay-module-video-status)
               (lambda () 'error))
              ((symbol-function 'frame-overlay-module-video-last-error)
               (lambda () "GPU device lost"))
              ((symbol-function 'frame-overlay-video-stop)
               (lambda () (setq stopped t)))
              ((symbol-function 'message)
               (lambda (format-string &rest args)
                 (setq reported (apply #'format format-string args)))))
      (frame-overlay-video-directory--tick)
      (should stopped)
      (should (string-match-p "GPU device lost" reported)))))

;;; Emacs frame hooks (no polling timer or native event thread)

(ert-deftest frame-overlay-test-tracking-follows-target-frame ()
  (let ((frame-overlay-auto-sync t)
        (frame-overlay--frame 'target)
        (frame-overlay--timer nil)
        (sync-count 0))
    (unwind-protect
        (cl-letf (((symbol-function 'frame-live-p)
                   (lambda (frame) (eq frame 'target)))
                  ((symbol-function 'frame-overlay-module-sync)
                   (lambda () (setq sync-count (1+ sync-count)) t))
                  ((symbol-function 'run-with-timer)
                   (lambda (&rest _) (error "Polling timer must not run"))))
          (frame-overlay--start-tracking)
          (should (memq #'frame-overlay--on-frame-change move-frame-functions))
          (should (memq #'frame-overlay--on-frame-change window-size-change-functions))
          (should-not frame-overlay--timer)
          (frame-overlay--on-frame-change 'other)
          (frame-overlay--on-frame-change 'target)
          (frame-overlay--on-frame-change 'target)
          (should (= sync-count 2)))
      (frame-overlay--stop-tracking))))

(ert-deftest frame-overlay-test-tracking-disabled ()
  (let ((frame-overlay-auto-sync nil)
        (frame-overlay--timer nil))
    (unwind-protect
        (progn
          (frame-overlay--start-tracking)
          (should-not (memq #'frame-overlay--on-frame-change move-frame-functions))
          (should-not (memq #'frame-overlay--on-frame-change window-size-change-functions)))
      (frame-overlay--stop-tracking))))

(ert-deftest frame-overlay-test-tracking-stop-removes-hooks ()
  (let ((frame-overlay-auto-sync t)
        (frame-overlay--timer nil))
    (unwind-protect
        (progn
          (frame-overlay--start-tracking)
          (frame-overlay--start-tracking)
          (should (= (cl-count #'frame-overlay--on-frame-change move-frame-functions) 1))
          (should (= (cl-count #'frame-overlay--on-frame-change window-size-change-functions) 1))
          (frame-overlay--stop-tracking)
          (should-not (memq #'frame-overlay--on-frame-change move-frame-functions))
          (should-not (memq #'frame-overlay--on-frame-change window-size-change-functions)))
      (frame-overlay--stop-tracking))))

(ert-deftest frame-overlay-test-tracking-legacy-timer-cancelled ()
  (let ((frame-overlay--timer nil)
        (frame-overlay-auto-sync nil))
    (unwind-protect
        (progn
          (setq frame-overlay--timer (run-with-timer 10 10 #'ignore))
          (frame-overlay--start-tracking)
          (should-not frame-overlay--timer))
      (frame-overlay--stop-tracking))))

(ert-deftest frame-overlay-test-deleted-frame-destroys-overlay ()
  (let ((frame-overlay--frame 'target)
        (destroy-count 0))
    (cl-letf (((symbol-function 'frame-overlay-destroy)
               (lambda () (setq destroy-count (1+ destroy-count)))))
      (frame-overlay--on-frame-delete 'another)
      (should (= destroy-count 0))
      (frame-overlay--on-frame-delete 'target)
      (should (= destroy-count 1)))))

;;; Video timing report (no DLL needed)

(ert-deftest frame-overlay-test-video-performance-returns-native-rows ()
  (let ((expected '((mf-read-sample 10 1.5 3.0 15.0))))
    (cl-letf (((symbol-function 'frame-overlay-module-video-performance)
               (lambda () expected)))
      (should (equal (frame-overlay-video-performance) expected)))))

(ert-deftest frame-overlay-test-video-performance-empty-rows ()
  (cl-letf (((symbol-function 'frame-overlay-module-video-performance)
             (lambda () '((pump-tick 0 0.0 0.0 0.0)))))
    (should (equal (cadar (frame-overlay-video-performance)) 0))))

(ert-deftest frame-overlay-test-video-diagnostics-returns-native-alist ()
  (let ((expected '((decoded-size 1920 1080)
                    (presented-size 480 270)
                    (decoded-frames . 100)
                    (queued-frames . 100)
                    (overwritten-frames . 10)
                    (presented-frames . 90)
                    (worker-cpu-total-ms . 120.0))))
    (cl-letf (((symbol-function 'frame-overlay-module-video-diagnostics)
               (lambda () expected)))
      (should (equal (frame-overlay-video-diagnostics) expected))
      (should (= (alist-get 'overwritten-frames
                            (frame-overlay-video-diagnostics)) 10)))))

(ert-deftest frame-overlay-test-video-diagnostics-no-frames ()
  (cl-letf (((symbol-function 'frame-overlay-module-video-diagnostics)
             (lambda () '((decoded-size 0 0)
                          (presented-size 0 0)
                          (decoded-frames . 0)))))
    (should (= (alist-get 'decoded-frames
                          (frame-overlay-video-diagnostics)) 0))))

;;; WASAPI GPU audio controls (no DLL or Windows required).

(ert-deftest frame-overlay-test-video-audio-gpu-options ()
  (let ((file (make-temp-file "frame-overlay-audio-" nil ".mp4"))
        (frame-overlay-video-backend 'gpu)
        (frame-overlay-video-audio-enabled t)
        (frame-overlay-video-audio-volume 42)
        (frame-overlay-video-audio-muted t)
        (frame-overlay--video-timer nil)
        received)
    (unwind-protect
        (cl-letf (((symbol-function 'window-system)
                   (lambda (&optional _frame) 'w32))
                  ((symbol-function 'frame-overlay--native-id)
                   (lambda (&rest _) 123))
                  ((symbol-function 'frame-overlay-module-video-play)
                   (lambda (&rest args) (setq received args) t))
                  ((symbol-function 'frame-overlay-module-video-stop)
                   (lambda () t))
                  ((symbol-function 'frame-overlay-playlist--stop-timer)
                   (lambda () nil))
                  ((symbol-function 'frame-overlay--start-tracking)
                   (lambda () nil)))
          (should (frame-overlay-video-play file))
          (should (= (length received) 15))
          (should (= (nth 12 received) 1))
          (should (= (nth 13 received) 42))
          (should (= (nth 14 received) 1))
          (should-not (timerp frame-overlay--video-timer)))
      (delete-file file))))

(ert-deftest frame-overlay-test-video-audio-cpu-disabled ()
  (let ((file (make-temp-file "frame-overlay-audio-cpu-" nil ".mp4"))
        (frame-overlay-video-backend 'cpu)
        (frame-overlay-video-audio-enabled t)
        (frame-overlay--video-timer nil)
        received)
    (unwind-protect
        (cl-letf (((symbol-function 'window-system)
                   (lambda (&optional _frame) 'w32))
                  ((symbol-function 'frame-overlay--native-id)
                   (lambda (&rest _) 123))
                  ((symbol-function 'frame-overlay-module-video-play)
                   (lambda (&rest args) (setq received args) t))
                  ((symbol-function 'frame-overlay-module-video-stop)
                   (lambda () t))
                  ((symbol-function 'frame-overlay-playlist--stop-timer)
                   (lambda () nil))
                  ((symbol-function 'frame-overlay--start-tracking)
                   (lambda () nil))
                  ((symbol-function 'run-with-timer)
                   (lambda (&rest _) nil)))
          (should (frame-overlay-video-play file))
          (should (= (nth 12 received) 0)))
      (delete-file file))))

(ert-deftest frame-overlay-test-video-audio-volume-validation ()
  (let ((frame-overlay-video-audio-volume 100)
        received)
    (cl-letf (((symbol-function 'frame-overlay-module-gpu-set-volume)
               (lambda (value) (setq received value) t)))
      (should (frame-overlay-video-set-volume 60))
      (should (= received 60))
      (should (= frame-overlay-video-audio-volume 60))
      (should-error (frame-overlay-video-set-volume -1) :type 'user-error)
      (should-error (frame-overlay-video-set-volume 101) :type 'user-error)
      (should-error (frame-overlay-video-set-volume 1.5) :type 'user-error))))

(ert-deftest frame-overlay-test-video-audio-muted ()
  (let ((frame-overlay-video-audio-muted nil)
        received)
    (cl-letf (((symbol-function 'frame-overlay-module-gpu-set-muted)
               (lambda (value) (setq received value) t)))
      (should (frame-overlay-video-set-muted t))
      (should received)
      (should frame-overlay-video-audio-muted)
      (should (frame-overlay-video-set-muted nil))
      (should-not received)
      (should-not frame-overlay-video-audio-muted))))

(ert-deftest frame-overlay-test-video-audio-status-pass-through ()
  (cl-letf (((symbol-function 'frame-overlay-module-gpu-audio-status)
             (lambda () 'no-stream))
            ((symbol-function 'frame-overlay-module-gpu-audio-last-error)
             (lambda () "No render endpoint")))
    (should (eq (frame-overlay-video-audio-status) 'no-stream))
    (should (equal (frame-overlay-video-audio-last-error)
                   "No render endpoint"))))

(provide 'frame-overlay-test)
;;; frame-overlay-test.el ends here
