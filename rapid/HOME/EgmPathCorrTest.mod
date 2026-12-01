MODULE EgmPathCorrTest
      ! ------------------------------------------------------------------
      ! Minimal EGM path-correction test path.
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
      !   3) The PC EGM server (EGM tab, Start Listening) must already be
      !      running before EGMGetId / EGMSetupUC are executed, otherwise
      !      the robot raises ERR_UDPUC_COMM.
      !   4) "ROB_1" must be the mechanical unit name in the virtual station.
      ! ------------------------------------------------------------------

      VAR egmident egmTestId;
      CONST string egmTestCfgName:="pathCorr";
      CONST string egmTestDevice:="UCdevice";
      CONST num egmTestRate:=48;

      PROC file_attributes()
            ! Empty on purpose; see header comment.
      ENDPROC

      PROC main_task()
            VAR robtarget pStart;
            VAR robtarget pMid;
            VAR robtarget pEnd;

            ! Short straight test path relative to the current TCP pose.
            ! Move in world -X (towards the robot base), 20 mm + 20 mm:
            !   - horizontal, so the path is never parallel to the tool Z axis
            !     (otherwise 50058 tool coordinate system error),
            !   - towards the base, so axis 3 is not pushed into its limit
            !     (otherwise 50050 / 50436 / 50026 near singularity).
            ! The robot must still be jogged to a normal mid-range pose first.
            pStart:=CRobT(\Tool:=currentTool\WObj:=wobj0);
            pMid:=Offs(pStart,-20,0,0);
            pEnd:=Offs(pStart,-40,0,0);
            TPWrite "EGM TEST start X/Y/Z = "+NumToStr(pStart.trans.x,3)+" / "+NumToStr(pStart.trans.y,3)+" / "+NumToStr(pStart.trans.z,3);
            TPWrite "EGM TEST mid   X/Y/Z = "+NumToStr(pMid.trans.x,3)+" / "+NumToStr(pMid.trans.y,3)+" / "+NumToStr(pMid.trans.z,3);
            TPWrite "EGM TEST end   X/Y/Z = "+NumToStr(pEnd.trans.x,3)+" / "+NumToStr(pEnd.trans.y,3)+" / "+NumToStr(pEnd.trans.z,3);

            EGMGetId egmTestId;
            EGMSetupUC ROB_1,egmTestId,egmTestCfgName,egmTestDevice\PathCorr\APTR;
            EGMActMove egmTestId,currentTool.tframe\SampleRate:=egmTestRate;
            WaitTime 0.2;

            ! Do NOT issue a MoveL to pStart: the robot is already there, and a
            ! zero-distance MoveL raises 50501 (short distance motion), which is
            ! unrecoverable and stops the task. EGM correction starts from the
            ! current pose on the first EGMMoveL.
            EGMMoveL egmTestId,pMid,v20,z1,currentTool\WObj:=wobj0;
            EGMMoveL egmTestId,pEnd,v20,fine,currentTool\WObj:=wobj0;

            EGMReset egmTestId;
            WaitTime 0.2;

            pEnd:=CRobT(\Tool:=currentTool\WObj:=wobj0);
            TPWrite "EGM TEST actual X/Y/Z = "+NumToStr(pEnd.trans.x,3)+" / "+NumToStr(pEnd.trans.y,3)+" / "+NumToStr(pEnd.trans.z,3);
      ENDPROC
ENDMODULE
