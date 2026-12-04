MODULE EgmPathCorrTestY
      ! ------------------------------------------------------------------
      ! Minimal EGM path-correction test path (Y-axis variant).
      ! Intended for RobotStudio virtual controller / IRC5 validation:
      !   - z_corr = 0      -> TCP must follow the nominal straight line
      !   - z_corr = +1 mm  -> TCP must be offset 1 mm along the tool Z axis
      !
      ! Notes:
      !   1) file_attributes is empty on purpose. The production metadata
      !      instructions block on the PC handshake (cmdVerified), which
      !      would hang when this module is started as a standalone test.
      !   2) The controller configuration names below must match exactly:
      !        External Motion Interface Data : pathCorr
      !        UdpUc device                   : UCdevice
      !        EGM sample rate                : 48 ms
      !        EGM pass count                 : 6
      !        tcp                            :xyktool
      !        wobj                           :wobj0
      !   3) The PC EGM server (EGM tab, Start Listening) must already be
      !      running before EGMGetId / EGMSetupUC are executed, otherwise
      !      the robot raises ERR_UDPUC_COMM.
      !   4) "ROB_1" must be the mechanical unit name in the virtual station.
      !   5) Never split the test path with intermediate "fine" stops: a fine
      !      termination pauses the EGM stream between EGMMoveL instructions
      !      and the controller can raise 41830 on the next send.
      ! ------------------------------------------------------------------

      VAR egmident egmTestId;
      CONST string egmTestCfgName:="pathCorr";
      CONST string egmTestDevice:="UCdevice";
      CONST num egmTestRate:=48;
      ! Single continuous segment along world Y. 80 mm at v5 is about 16 s
      ! (~330 EGM frames). Flip the sign if the robot is close to a limit.
      CONST num egmTestLengthMm:=80;

      PROC file_attributes()
            ! Empty on purpose; see header comment.
      ENDPROC

      PROC main_task()
            VAR robtarget pStart;
            VAR robtarget pEnd;

            ! Straight horizontal test path relative to the current TCP pose.
            ! Horizontal keeps the path perpendicular to the tool Z axis
            ! (otherwise 50058), and 80 mm is short enough to stay inside the
            ! working range from a normal mid-range pose.
            pStart:=CRobT(\Tool:=currentTool\WObj:=wobj0);
            pEnd:=Offs(pStart,0,egmTestLengthMm,0);
            TPWrite "EGM TEST start X/Y/Z = "+NumToStr(pStart.trans.x,3)+" / "+NumToStr(pStart.trans.y,3)+" / "+NumToStr(pStart.trans.z,3);
            TPWrite "EGM TEST end   X/Y/Z = "+NumToStr(pEnd.trans.x,3)+" / "+NumToStr(pEnd.trans.y,3)+" / "+NumToStr(pEnd.trans.z,3);

            EGMGetId egmTestId;
            EGMSetupUC ROB_1,egmTestId,egmTestCfgName,egmTestDevice\PathCorr\APTR;
            EGMActMove egmTestId,currentTool.tframe\SampleRate:=egmTestRate;
            WaitTime 0.2;

            ! Do NOT issue a MoveL to pStart: the robot is already there, and a
            ! zero-distance MoveL raises 50501 (short distance motion), which is
            ! unrecoverable and stops the task. EGM correction starts from the
            ! current pose on the first EGMMoveL.
            !
            ! One continuous move: no intermediate fine stop, no reversal, so
            ! the EGM stream is never paused in the middle of the session.
            EGMMoveL egmTestId,pEnd,v5,fine,currentTool\WObj:=wobj0;

            EGMReset egmTestId;
            WaitTime 0.2;

            pEnd:=CRobT(\Tool:=currentTool\WObj:=wobj0);
            TPWrite "EGM TEST actual X/Y/Z = "+NumToStr(pEnd.trans.x,3)+" / "+NumToStr(pEnd.trans.y,3)+" / "+NumToStr(pEnd.trans.z,3);
      ENDPROC
ENDMODULE
